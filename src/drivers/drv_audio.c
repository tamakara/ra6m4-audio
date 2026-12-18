#include "drivers/drv_audio.h"

#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "hal_data.h"

static int32_t s_tx_buf[2][AUDIO_SLOT_WORDS] __attribute__((aligned(4)));
static int32_t s_rx_buf[2][AUDIO_SLOT_WORDS] __attribute__((aligned(4)));

static drv_audio_process_cb_t s_process_cb  = NULL;
static TaskHandle_t           s_audio_task  = NULL;
static volatile bool          s_suspended   = false;
static bool                   s_inited      = false;
static drv_audio_perf_t       s_perf        = {0};
static uint64_t               s_dsp_us_acc  = 0U;

static void dwt_cycle_counter_enable(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT       = 0U;
    DWT->CTRL        |= DWT_CTRL_CYCCNTENA_Msk;
}

void i2s0_callback(i2s_callback_args_t *p_args)
{
    if (NULL == p_args)
    {
        return;
    }

    /* 全双工 writeRead 每块完成先报 RX_FULL、若停流才报 IDLE；仅在 RX_FULL 触发无缝乒乓，避免双通知 FSP_ERR_IN_USE */
    if (I2S_EVENT_RX_FULL == p_args->event)
    {
        if (NULL != s_audio_task)
        {
            BaseType_t higher_woken = pdFALSE;
            vTaskNotifyGiveFromISR(s_audio_task, &higher_woken);
            portYIELD_FROM_ISR(higher_woken);
        }
    }
}

void drv_audio_set_amp_enable(bool enable)
{
    bsp_io_level_t level = enable ? BSP_IO_LEVEL_HIGH : BSP_IO_LEVEL_LOW;
    (void) g_ioport.p_api->pinWrite(g_ioport.p_ctrl, AMP_SD_MODE, level);
}

static void audio_dsp_task(void *pvParameters)
{
    FSP_PARAMETER_NOT_USED(pvParameters);

    uint32_t buf_idx = 0U;
    uint32_t clk_mhz = R_FSP_SystemClockHzGet(FSP_PRIV_CLOCK_ICLK) / 1000000U;
    if (0U == clk_mhz)
    {
        clk_mhz = 192U;
    }

    memset(s_tx_buf, 0, sizeof(s_tx_buf));
    memset(s_rx_buf, 0, sizeof(s_rx_buf));

    /* 启动第 0 块全双工传输 */
    fsp_err_t init_err = g_i2s0.p_api->writeRead(g_i2s0.p_ctrl, s_tx_buf[0], s_rx_buf[0], AUDIO_BLOCK_BYTES);
    if (FSP_SUCCESS != init_err)
    {
        s_perf.i2s_err_count++;
        s_perf.last_err_code = (uint32_t) init_err;
    }

    for (;;)
    {
        if (s_suspended)
        {
            vTaskDelay(pdMS_TO_TICKS(20U));
            continue;
        }

        /* 排队下一块乒乓缓冲，确保全双工无断流 */
        uint32_t next_idx = buf_idx ^ 1U;
        uint32_t cyc_start = DWT->CYCCNT;
        if (NULL != s_process_cb)
        {
            s_process_cb(s_rx_buf[buf_idx], s_tx_buf[next_idx], AUDIO_FRAME_SAMPLES);
        }
        else
        {
            memset(s_tx_buf[next_idx], 0, AUDIO_BLOCK_BYTES);
        }
        uint32_t cyc_elapsed = DWT->CYCCNT - cyc_start;
        uint32_t us = cyc_elapsed / clk_mhz;

        s_perf.dma_blocks++;
        s_perf.last_dsp_us = us;
        if (us > s_perf.max_dsp_us)
        {
            s_perf.max_dsp_us = us;
        }
        s_dsp_us_acc += us;
        s_perf.avg_dsp_us = (uint32_t) (s_dsp_us_acc / s_perf.dma_blocks);

        /* 等待当前块 RX_FULL / IDLE 通知，最多等 50 ms 防死锁 */
        if (0U == ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50U)))
        {
            s_perf.i2s_err_count++;
            s_perf.last_err_code = 0xFFU; /* 超时无 I2S 时钟/中断 */
        }

        if (!s_suspended)
        {
            fsp_err_t err = g_i2s0.p_api->writeRead(g_i2s0.p_ctrl,
                                                    s_tx_buf[next_idx],
                                                    s_rx_buf[next_idx],
                                                    AUDIO_BLOCK_BYTES);
            if (FSP_SUCCESS != err)
            {
                s_perf.i2s_err_count++;
                s_perf.last_err_code = (uint32_t) err;
            }
            buf_idx = next_idx;
        }
    }
}

bool drv_audio_init(drv_audio_process_cb_t process_cb)
{
    if (s_inited)
    {
        return true;
    }

    s_process_cb = process_cb;
    drv_audio_set_amp_enable(false); /* 上电锁死硬件静音防爆音 */
    dwt_cycle_counter_enable();

    /* 1. 启动 GPT1 内部 2.087 MHz 音频基准时钟 (GTIOC1A -> SSIE0) */
    if (FSP_SUCCESS != g_timer_audio_clk.p_api->open(g_timer_audio_clk.p_ctrl, g_timer_audio_clk.p_cfg))
    {
        return false;
    }
    if (FSP_SUCCESS != g_timer_audio_clk.p_api->start(g_timer_audio_clk.p_ctrl))
    {
        return false;
    }

    /* 2. 打开全双工 SSIE0 (配合 g_transfer0 TX / g_transfer1 RX DTC) */
    if (FSP_SUCCESS != g_i2s0.p_api->open(g_i2s0.p_ctrl, g_i2s0.p_cfg))
    {
        return false;
    }

    s_inited = true;
    return true;
}

bool drv_audio_start(void)
{
    if ((!s_inited) || (NULL != s_audio_task))
    {
        return s_inited;
    }

    BaseType_t ret = xTaskCreate(audio_dsp_task,
                                 "audio_dsp",
                                 1024U,
                                 NULL,
                                 tskIDLE_PRIORITY + 4U,
                                 &s_audio_task);
    return (pdPASS == ret);
}

void drv_audio_suspend(void)
{
    if (!s_inited)
    {
        return;
    }

    s_suspended = true;
    drv_audio_set_amp_enable(false);
    vTaskDelay(pdMS_TO_TICKS(15U));
    (void) g_i2s0.p_api->stop(g_i2s0.p_ctrl);
    (void) g_i2s0.p_api->close(g_i2s0.p_ctrl);
    (void) g_timer_audio_clk.p_api->stop(g_timer_audio_clk.p_ctrl);
    (void) g_timer_audio_clk.p_api->close(g_timer_audio_clk.p_ctrl);
}

void drv_audio_resume(void)
{
    if (!s_inited)
    {
        return;
    }

    drv_audio_set_amp_enable(false);
    (void) g_timer_audio_clk.p_api->open(g_timer_audio_clk.p_ctrl, g_timer_audio_clk.p_cfg);
    (void) g_timer_audio_clk.p_api->start(g_timer_audio_clk.p_ctrl);
    (void) g_i2s0.p_api->open(g_i2s0.p_ctrl, g_i2s0.p_cfg);
    s_suspended = false;
    (void) g_i2s0.p_api->writeRead(g_i2s0.p_ctrl, s_tx_buf[0], s_rx_buf[0], AUDIO_BLOCK_BYTES);
}

void drv_audio_get_perf(drv_audio_perf_t *out_perf)
{
    if (NULL == out_perf)
    {
        return;
    }

    taskENTER_CRITICAL();
    *out_perf = s_perf;
    taskEXIT_CRITICAL();
}
