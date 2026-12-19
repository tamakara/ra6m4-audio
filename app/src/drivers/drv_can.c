#include "drivers/drv_can.h"

#include <string.h>

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"
#include "hal_data.h"

#define DRV_CAN_RX_QUEUE_DEPTH (16U)
#define DRV_CAN_TX_MAILBOX     (0U)

static QueueHandle_t     s_rx_queue   = NULL;
static SemaphoreHandle_t s_tx_mutex   = NULL;
static SemaphoreHandle_t s_tx_done    = NULL;
static drv_can_stats_t   s_stats      = {0};
static bool              s_inited     = false;

void can0_callback(can_callback_args_t *p_args)
{
    if (NULL == p_args)
    {
        return;
    }

    BaseType_t higher_woken = pdFALSE;

    switch (p_args->event)
    {
        case CAN_EVENT_RX_COMPLETE:
        {
            if (NULL != s_rx_queue)
            {
                drv_can_msg_t msg;
                msg.id         = p_args->frame.id;
                msg.dlc        = (p_args->frame.data_length_code > 8U) ? 8U : p_args->frame.data_length_code;
                msg.rx_tick_ms = (uint32_t) (xTaskGetTickCountFromISR() * portTICK_PERIOD_MS);
                memcpy(msg.data, p_args->frame.data, msg.dlc);

                if (pdTRUE == xQueueSendFromISR(s_rx_queue, &msg, &higher_woken))
                {
                    s_stats.rx_count++;
                }
                else
                {
                    s_stats.rx_drop_count++;
                }
            }
            break;
        }

        case CAN_EVENT_TX_COMPLETE:
        {
            s_stats.tx_count++;
            if (NULL != s_tx_done)
            {
                (void) xSemaphoreGiveFromISR(s_tx_done, &higher_woken);
            }
            break;
        }

        default:
        {
            s_stats.bus_err_count++;
            break;
        }
    }

    portYIELD_FROM_ISR(higher_woken);
}

void drv_can_set_standby(bool standby)
{
    bsp_io_level_t level = standby ? BSP_IO_LEVEL_HIGH : BSP_IO_LEVEL_LOW;
    (void) g_ioport.p_api->pinWrite(g_ioport.p_ctrl, CAN_STB, level);
}

bool drv_can_init(void)
{
    if (s_inited)
    {
        return true;
    }

    s_rx_queue = xQueueCreate(DRV_CAN_RX_QUEUE_DEPTH, sizeof(drv_can_msg_t));
    s_tx_mutex = xSemaphoreCreateMutex();
    s_tx_done  = xSemaphoreCreateBinary();
    if ((NULL == s_rx_queue) || (NULL == s_tx_mutex) || (NULL == s_tx_done))
    {
        return false;
    }

    /* 先使能 TJA1042 进入正常收发模式，再打开 CAN0 控制器 */
    drv_can_set_standby(false);

    fsp_err_t err = g_can0.p_api->open(g_can0.p_ctrl, g_can0.p_cfg);
    if (FSP_SUCCESS != err)
    {
        return false;
    }

    s_inited = true;
    return true;
}

bool drv_can_send(uint32_t std_id, const uint8_t *data, uint8_t dlc, uint32_t timeout_ms)
{
    if ((!s_inited) || (NULL == data) || (dlc > 8U))
    {
        return false;
    }

    if (pdTRUE != xSemaphoreTake(s_tx_mutex, pdMS_TO_TICKS(timeout_ms)))
    {
        return false;
    }

    can_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.id               = std_id;
    frame.id_mode          = CAN_ID_MODE_STANDARD;
    frame.type             = CAN_FRAME_TYPE_DATA;
    frame.data_length_code = dlc;
    memcpy(frame.data, data, dlc);

    (void) xSemaphoreTake(s_tx_done, 0);

    bool ok = false;
    if (FSP_SUCCESS == g_can0.p_api->write(g_can0.p_ctrl, DRV_CAN_TX_MAILBOX, &frame))
    {
        if (pdTRUE == xSemaphoreTake(s_tx_done, pdMS_TO_TICKS(timeout_ms)))
        {
            ok = true;
        }
    }

    (void) xSemaphoreGive(s_tx_mutex);
    return ok;
}

bool drv_can_recv(drv_can_msg_t *out_msg, uint32_t timeout_ms)
{
    if ((!s_inited) || (NULL == out_msg))
    {
        return false;
    }

    return (pdTRUE == xQueueReceive(s_rx_queue, out_msg, pdMS_TO_TICKS(timeout_ms)));
}

void drv_can_get_stats(drv_can_stats_t *out_stats)
{
    if (NULL == out_stats)
    {
        return;
    }

    taskENTER_CRITICAL();
    *out_stats = s_stats;
    taskEXIT_CRITICAL();
}

void drv_can_suspend(void)
{
    if (s_inited)
    {
        (void) g_can0.p_api->close(g_can0.p_ctrl);
    }
}

void drv_can_resume(void)
{
    if (s_inited)
    {
        drv_can_set_standby(false);
        (void) g_can0.p_api->open(g_can0.p_ctrl, g_can0.p_cfg);
    }
}
