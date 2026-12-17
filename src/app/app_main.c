#include "app/app_main.h"

#include "FreeRTOS.h"
#include "task.h"
#include "bsp_api.h"

#include "bsp/bsp_io.h"
#include "bsp/bsp_uart.h"
#include "drivers/drv_can.h"
#include "drivers/drv_nvm.h"
#include "middleware/can_matrix.h"
#include "middleware/uds_server.h"

#define KEY_SCAN_PERIOD_MS  (20U)
#define CAN_TX_PERIOD_MS    (100U)
#define HEARTBEAT_PERIOD_MS (500U)

static void key_scan_task(void *pvParameters)
{
    FSP_PARAMETER_NOT_USED(pvParameters);

    bool prev_state[BSP_KEY_COUNT] = {false, false};

    for (;;)
    {
        for (uint32_t i = 0U; i < (uint32_t) BSP_KEY_COUNT; i++)
        {
            bool now = bsp_key_is_pressed((bsp_key_t) i);

            if (now && (!prev_state[i]))
            {
                uint32_t ms = (uint32_t) (xTaskGetTickCount() * portTICK_PERIOD_MS);
                if (BSP_KEY_SW1 == (bsp_key_t) i)
                {
                    bsp_led_toggle(BSP_LED2);
                    bsp_uart_printf("[%lu ms] SW1 pressed -> LED2 toggled\r\n", (unsigned long) ms);
                }
                else
                {
                    bsp_led_toggle(BSP_LED3);
                    bsp_uart_printf("[%lu ms] SW2 pressed -> LED3 toggled\r\n", (unsigned long) ms);
                }
            }
            prev_state[i] = now;
        }

        vTaskDelay(pdMS_TO_TICKS(KEY_SCAN_PERIOD_MS));
    }
}

static void can_rx_task(void *pvParameters)
{
    FSP_PARAMETER_NOT_USED(pvParameters);

    drv_can_msg_t msg;
    uint32_t      rx_log_div = 0U;

    for (;;)
    {
        /* 5 ms 超时轮询，兼顾及时接收 CAN 帧与驱动 ISO-TP CF 发送/S3 超时 */
        if (drv_can_recv(&msg, 5U))
        {
            if (uds_server_on_can_rx(msg.id, msg.data, msg.dlc, msg.rx_tick_ms))
            {
                /* 已由 ISO-TP / UDS 诊断服务消费 */
            }
            else if (can_matrix_process_rx(msg.id, msg.data, msg.dlc, msg.rx_tick_ms))
            {
                rx_log_div++;
                if (0U == (rx_log_div % 10U))
                {
                    can_vehicle_state_t st;
                    can_matrix_get_state(&st);
                    bsp_uart_printf("[%lu ms] CAN RX | Spd=%u.%u km/h Turn=%u Belt=%u Gear=%u | Radar=%u cm Alert=%u EQ=%u | CntErr=%lu/%lu\r\n",
                                    (unsigned long) msg.rx_tick_ms,
                                    (unsigned int) (st.speed_0p1_kmh / 10U),
                                    (unsigned int) (st.speed_0p1_kmh % 10U),
                                    (unsigned int) st.turn_signal,
                                    (unsigned int) st.seatbelt_unbuckled,
                                    (unsigned int) st.gear_pos,
                                    (unsigned int) st.radar_dist_cm,
                                    (unsigned int) st.adas_alert_level,
                                    (unsigned int) st.eq_preset_req,
                                    (unsigned long) st.bcm_cnt_err,
                                    (unsigned long) st.adas_cnt_err);
                }
            }
        }

        uint32_t now_ms = (uint32_t) (xTaskGetTickCount() * portTICK_PERIOD_MS);
        uds_server_poll(now_ms);

        bool is_timeout = false;
        if (can_matrix_check_timeout(now_ms, &is_timeout))
        {
            bsp_led_set(BSP_LED3, is_timeout);
            if (is_timeout)
            {
                (void) drv_nvm_set_dtc(NVM_DTC_BIT_BCM_TIMEOUT);
            }
            bsp_uart_printf("[%lu ms] BCM 0x100 %s!\r\n",
                            (unsigned long) now_ms,
                            is_timeout ? "TIMEOUT (>500ms, DTC 0xC10087 logged)" : "RECOVERED");
        }
    }
}

static void can_tx_task(void *pvParameters)
{
    FSP_PARAMETER_NOT_USED(pvParameters);

    TickType_t last_wake = xTaskGetTickCount();
    uint8_t    alive_cnt = 0U;

    for (;;)
    {
        can_vehicle_state_t vstate;
        drv_can_stats_t     cstats;
        can_matrix_get_state(&vstate);
        drv_can_get_stats(&cstats);

        can_audio_status_t status;
        status.active_chime_type  = vstate.adas_alert_level;
        status.node_state         = vstate.bcm_timeout ? CAN_NODE_STATE_BCM_TIMEOUT : CAN_NODE_STATE_NORMAL;
        status.bcm_timeout_flag   = vstate.bcm_timeout;
        status.current_gain_db    = 0;
        status.ambient_noise_dbfs = -60;
        uint32_t total_err        = vstate.bcm_cnt_err + vstate.adas_cnt_err + cstats.bus_err_count;
        status.rx_error_count     = (total_err > 255U) ? 255U : (uint8_t) total_err;
        status.alive_counter      = alive_cnt;
        alive_cnt                 = (uint8_t) ((alive_cnt + 1U) & 0x0FU);

        uint8_t tx_buf[8];
        can_matrix_pack_status(&status, tx_buf);
        (void) drv_can_send(CAN_ID_AUDIO_NODE_STATUS, tx_buf, 8U, 20U);

        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(CAN_TX_PERIOD_MS));
    }
}

void app_main_run(void)
{
    bsp_io_init();
    (void) bsp_uart_init();

    uint32_t iclk_hz  = R_FSP_SystemClockHzGet(FSP_PRIV_CLOCK_ICLK);
    uint32_t pclka_hz = R_FSP_SystemClockHzGet(FSP_PRIV_CLOCK_PCLKA);
    uint32_t pclkb_hz = R_FSP_SystemClockHzGet(FSP_PRIV_CLOCK_PCLKB);

    bsp_uart_printf("\r\n========================================\r\n");
    bsp_uart_printf(" ra6m4-audio | Firmware Boot (R7FA6M4AF)\r\n");
    bsp_uart_printf(" ICLK  : %lu Hz\r\n", (unsigned long) iclk_hz);
    bsp_uart_printf(" PCLKA : %lu Hz\r\n", (unsigned long) pclka_hz);
    bsp_uart_printf(" PCLKB : %lu Hz\r\n", (unsigned long) pclkb_hz);
    bsp_uart_printf(" Heap  : %u B free\r\n", (unsigned int) xPortGetFreeHeapSize());
    bsp_uart_printf("========================================\r\n");

    bool nvm_ok = drv_nvm_init();
    nvm_data_t nvm;
    drv_nvm_get(&nvm);
    bsp_uart_printf("drv_nvm_init: %s | EQ=%u SVC=%u DTC=0x%08lX Writes=%lu\r\n",
                    nvm_ok ? "OK" : "FAIL",
                    (unsigned int) nvm.eq_preset,
                    (unsigned int) nvm.svc_enable,
                    (unsigned long) nvm.dtc_mask,
                    (unsigned long) nvm.write_count);

    can_matrix_init();
    uds_server_init();
    bool can_ok = drv_can_init();
    bsp_uart_printf("drv_can_init (500 kbps): %s\r\n", can_ok ? "OK" : "FAIL");

    (void) xTaskCreate(key_scan_task, "key_scan", 512U, NULL, tskIDLE_PRIORITY + 2U, NULL);
    (void) xTaskCreate(can_rx_task,   "can_rx",   1024U, NULL, tskIDLE_PRIORITY + 3U, NULL);
    (void) xTaskCreate(can_tx_task,   "can_tx",   512U, NULL, tskIDLE_PRIORITY + 3U, NULL);

    uint32_t beat = 0U;
    for (;;)
    {
        bsp_led_toggle(BSP_LED1);
        beat++;

        if (0U == (beat % 10U))
        {
            drv_can_stats_t cstats;
            drv_can_get_stats(&cstats);
            uint32_t ms = (uint32_t) (xTaskGetTickCount() * portTICK_PERIOD_MS);
            bsp_uart_printf("[%lu ms] Heartbeat #%lu | CAN rx=%lu tx=%lu err=%lu | UDS=%s | FreeHeap=%u B\r\n",
                            (unsigned long) ms,
                            (unsigned long) (beat / 10U),
                            (unsigned long) cstats.rx_count,
                            (unsigned long) cstats.tx_count,
                            (unsigned long) cstats.bus_err_count,
                            uds_server_is_extended_session() ? "EXT" : "DEF",
                            (unsigned int) xPortGetFreeHeapSize());
        }

        vTaskDelay(pdMS_TO_TICKS(HEARTBEAT_PERIOD_MS));
    }
}
