#include "app/app_main.h"

#include "FreeRTOS.h"
#include "task.h"
#include "bsp_api.h"

#include "bsp/bsp_io.h"
#include "bsp/bsp_uart.h"
#include "drivers/drv_can.h"
#include "drivers/drv_nvm.h"
#include "drivers/drv_power.h"
#include "middleware/can_matrix.h"
#include "middleware/uds_server.h"

#define KEY_SCAN_PERIOD_MS   (20U)
#define CAN_TX_PERIOD_MS     (100U)
#define HEARTBEAT_PERIOD_MS  (500U)
#define CAN_IDLE_SLEEP_MS    (15000U) /* 总线静默 15 秒自动进入 Software Standby */
#define RTC_WAKE_PERIOD_SEC  (15U)    /* 休眠 15 秒后由 32.768 kHz RTC 定时唤醒 */

static volatile uint32_t s_last_can_rx_ms = 0U;
static volatile bool     s_manual_sleep   = false;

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
                    bsp_uart_printf("[%lu ms] SW1 pressed\r\n", (unsigned long) ms);
                }
                else
                {
                    bsp_uart_printf("[%lu ms] SW2 pressed -> Request immediate Standby!\r\n", (unsigned long) ms);
                    s_manual_sleep = true;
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
        if (drv_can_recv(&msg, 5U))
        {
            s_last_can_rx_ms = msg.rx_tick_ms;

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

    bool pwr_ok = drv_power_init();
    bsp_uart_printf("drv_power_init (Standby/IRQ10/IRQ1/RTC): %s\r\n", pwr_ok ? "OK" : "FAIL");
    bsp_uart_printf("Hint: Press SW2 to sleep now, or wait 15s CAN idle (wake: SW1 / CAN / RTC 15s)\r\n");

    s_last_can_rx_ms = (uint32_t) (xTaskGetTickCount() * portTICK_PERIOD_MS);

    (void) xTaskCreate(key_scan_task, "key_scan", 512U, NULL, tskIDLE_PRIORITY + 2U, NULL);
    (void) xTaskCreate(can_rx_task,   "can_rx",   1024U, NULL, tskIDLE_PRIORITY + 3U, NULL);
    (void) xTaskCreate(can_tx_task,   "can_tx",   512U, NULL, tskIDLE_PRIORITY + 3U, NULL);

    uint32_t beat = 0U;
    for (;;)
    {
        uint32_t now_ms = (uint32_t) (xTaskGetTickCount() * portTICK_PERIOD_MS);
        bool can_idle = ((now_ms - s_last_can_rx_ms) >= CAN_IDLE_SLEEP_MS);

        /* 仅当不在 UDS 扩展诊断会话时允许休眠（车规诊断期锁止休眠） */
        if ((s_manual_sleep || can_idle) && (!uds_server_is_extended_session()))
        {
            s_manual_sleep = false;
            bsp_uart_printf("[%lu ms] Entering Software Standby (wake: SW1 / CAN / RTC %us)...\r\n",
                            (unsigned long) now_ms,
                            (unsigned int) RTC_WAKE_PERIOD_SEC);
            vTaskDelay(pdMS_TO_TICKS(30U)); /* 等待串口日志最后一字节发送完毕 */

            drv_wakeup_src_t src = drv_power_enter_standby(RTC_WAKE_PERIOD_SEC);
            uds_server_set_runtime_info((uint8_t) src, -60);

            uint32_t wake_ms = (uint32_t) (xTaskGetTickCount() * portTICK_PERIOD_MS);
            s_last_can_rx_ms = wake_ms;
            bsp_uart_printf("[%lu ms] Woke up from Standby! Source = %s (code=%u)\r\n",
                            (unsigned long) wake_ms,
                            drv_power_wakeup_name(src),
                            (unsigned int) src);
        }

        bsp_led_toggle(BSP_LED1);
        beat++;

        if (0U == (beat % 10U))
        {
            drv_can_stats_t cstats;
            drv_can_get_stats(&cstats);
            bsp_uart_printf("[%lu ms] Heartbeat #%lu | CAN rx=%lu tx=%lu | UDS=%s | LastWake=%s | Heap=%u B\r\n",
                            (unsigned long) now_ms,
                            (unsigned long) (beat / 10U),
                            (unsigned long) cstats.rx_count,
                            (unsigned long) cstats.tx_count,
                            uds_server_is_extended_session() ? "EXT" : "DEF",
                            drv_power_wakeup_name(drv_power_get_last_wakeup()),
                            (unsigned int) xPortGetFreeHeapSize());
        }

        vTaskDelay(pdMS_TO_TICKS(HEARTBEAT_PERIOD_MS));
    }
}
