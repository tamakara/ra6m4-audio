#include "drivers/drv_audio.h"

#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "hal_data.h"

static int32_t s_tx_buf[2][AUDIO_SLOT_WORDS] __attribute__((aligned(4)));
static int32_t s_rx_buf[2][AUDIO_SLOT_WORDS] __attribute__((aligned(4)));

static drv_audio_process_cb_t s_process_cb  = NULL;
static TaskHandle_t           s_audio_task  = NULL;
static volatile uint32_t      s_tx_active   = 0U; /* 当前硬件正在播的 TX 缓冲 */
static volatile uint32_t      s_rx_active   = 0U; /* 当前硬件正在录的 RX 缓冲 */
static volatile uint32_t      s_rx_ready    = 0U; /* 刚录完可供 DSP 消费的 RX 缓冲 */
static volatile bool          s_stream_idle = false;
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
    if ((NULL == p_args) || s_suspended)
    {
        return;
    }

    BaseType_t higher_woken = pdFALSE;

    switch (p_args->event)
    {
        case I2S_EVENT_TX_EMPTY:
        {
            /* TX FIFO 仍有半满 (~500 us) 余量，立刻接力下一块 TX 缓冲 -> 零断流、零下溢 */
            uint32_t next_tx = s_tx_active ^ 1U;
            fsp_err_t err = g_i2s0.p_api->write(g_i2s0.p_ctrl, s_tx_buf[next_tx], AUDIO_BLOCK_BYTES);
            if (FSP_SUCCESS == err)
            {
                s_tx_active = next_tx;
            }
            else
            {
                s_perf.i2s_err_count++;
                s_perf.last_err_code = (uint32_t) err;
            }

            if (NULL != s_audio_task)
            {
                vTaskNotifyGiveFromISR(s_audio_task, &higher_woken);
                portYIELD_FROM_ISR(higher_woken);
            }
            break;
        }

        case I2S_EVENT_RX_FULL:
        {
            /* 当前 RX 缓冲刚录满，立刻切到另一块 RX 缓冲继续无缝采集麦克风 */
            s_rx_ready = s_rx_active;
            uint32_t next_rx = s_rx_active ^ 1U;
            fsp_err_t err = g_i2s0.p_api->read(g_i2s0.p_ctrl, s_rx_buf[next_rx], AUDIO_BLOCK_BYTES);
            if (FSP_SUCCESS == err)
            {
                s_rx_active = next_rx;
            }
            else
            {
                s_perf.i2s_err_count++;
                s_perf.last_err_code = (uint32_t) err;
            }
            break;
        }

        case I2S_EVENT_IDLE:
        {
            s_stream_idle = true;
            if (NULL != s_audio_task)
            {
                vTaskNotifyGiveFromISR(s_audio_task, &higher_woken);
                portYIELD_FROM_ISR(higher_woken);
            }
            break;
        }

        default:
            break;
    }
}

void drv_audio_set_amp_enable(bool enable)
{
    bsp_io_level_t level = enable ? BSP_IO_LEVEL_HIGH : BSP_IO_LEVEL_LOW;
    (void) g_ioport.p_api->pinWrite(g_ioport.p_ctrl, AMP_SD_MODE, level);
}

static void audio_start_full_duplex(void)
{
    memset(s_tx_buf, 0, sizeof(s_tx_buf));
    memset(s_rx_buf, 0, sizeof(s_rx_buf));
    s_tx_active   = 0U;
    s_rx_active   = 0U;
    s_rx_ready    = 0U;
    s_stream_idle = false;

    /* 首次调用 writeRead 同时拉起全双工 TEN+REN；随后 TX/RX 各自独立零断流乒乓续传 */
    fsp_err_t err = g_i2s0.p_api->writeRead(g_i2s0.p_ctrl, s_tx_buf[0], s_rx_buf[0], AUDIO_BLOCK_BYTES);
    if (FSP_SUCCESS != err)
    {
        s_perf.i2s_err_count++;
        s_perf.last_err_code = (uint32_t) err;
    }
}

static void audio_dsp_task(void *pvParameters)
{
    FSP_PARAMETER_NOT_USED(pvParameters);

    uint32_t clk_mhz = R_FSP_SystemClockHzGet(FSP_PRIV_CLOCK_ICLK) / 1000000U;
    if (0U == clk_mhz)
    {
        clk_mhz = 192U;
    }

    audio_start_full_duplex();

    for (;;)
    {
        if (s_suspended)
        {
            vTaskDelay(pdMS_TO_TICKS(20U));
            continue;
        }

        if (0U == ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50U)))
        {
            s_stream_idle = true;
        }

        if (s_suspended)
        {
            continue;
        }

        if (s_stream_idle)
        {
            audio_start_full_duplex();
            continue;
        }

        /* 后台 7.85 ms 充裕窗口：消费最新录完的 RX 缓冲，并提前合成填充空闲的那块 TX 缓冲 */
        uint32_t fill_tx   = s_tx_active ^ 1U;
        uint32_t read_rx   = s_rx_ready;
        uint32_t cyc_start = DWT->CYCCNT;
        if (NULL != s_process_cb)
        {
            s_process_cb(s_rx_buf[read_rx], s_tx_buf[fill_tx], AUDIO_FRAME_SAMPLES);
        }
        else
        {
            memset(s_tx_buf[fill_tx], 0, AUDIO_BLOCK_BYTES);
        }
        uint32_t us = (DWT->CYCCNT - cyc_start) / clk_mhz;

        s_perf.dma_blocks++;
        s_perf.last_dsp_us = us;
        if (us > s_perf.max_dsp_us)
        {
            s_perf.max_dsp_us = us;
        }
        s_dsp_us_acc += us;
        s_perf.avg_dsp_us = (uint32_t) (s_dsp_us_acc / s_perf.dma_blocks);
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

    /* 1. 启动 GPT0 2.087 MHz 音频基准时钟 (P415 GTIOC0A -> P708 AUDIO_CLK) */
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
    audio_start_full_duplex();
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
