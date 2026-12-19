#include "app/app_main.h"

#include "FreeRTOS.h"
#include "task.h"
#include "bsp_api.h"

#include "bsp/bsp_io.h"
#include "bsp/bsp_uart.h"
#include "drivers/drv_audio.h"
#include "drivers/drv_can.h"
#include "drivers/drv_nvm.h"
#include "drivers/drv_power.h"
#include "middleware/audio_dsp.h"
#include "middleware/can_matrix.h"
#include "middleware/uds_server.h"

#define KEY_SCAN_PERIOD_MS   (20U)
#define CAN_TX_PERIOD_MS     (100U)
#define HEARTBEAT_PERIOD_MS  (500U)
#define CAN_IDLE_SLEEP_MS    (30000U) /* 30 秒无交互自动休眠，方便音频实测 */
#define RTC_WAKE_PERIOD_SEC  (15U)

static volatile uint32_t s_last_activity_ms = 0U;
static volatile bool     s_manual_sleep     = false;

static void key_scan_task(void *pvParameters)
{
    FSP_PARAMETER_NOT_USED(pvParameters);

    bool    prev_state[BSP_KEY_COUNT] = {false, false};
    uint8_t demo_idx                  = 0U;

    for (;;)
    {
        for (uint32_t i = 0U; i < (uint32_t) BSP_KEY_COUNT; i++)
        {
            bool now = bsp_key_is_pressed((bsp_key_t) i);

            if (now && (!prev_state[i]))
            {
                uint32_t ms = (uint32_t) (xTaskGetTickCount() * portTICK_PERIOD_MS);
                s_last_activity_ms = ms;

                if (BSP_KEY_SW1 == (bsp_key_t) i)
                {
                    demo_idx = (uint8_t) ((demo_idx % 4U) + 1U);
                    if (4U == demo_idx)
                    {
                        /* 同时触发安全带和弦 + ADAS 告警，实听 Ducking 闪避混音效果 */
                        audio_dsp_trigger_chime(CHIME_SEATBELT, 0U);
                        audio_dsp_trigger_chime(CHIME_ADAS, 0U);
                        bsp_uart_printf("[%lu ms] SW1 -> Chime: ADAS + Seatbelt (Ducking Mix)\r\n", (unsigned long) ms);
                    }
                    else if (3U == demo_idx)
                    {
                        audio_dsp_trigger_chime(CHIME_RADAR, 45U);
                        bsp_uart_printf("[%lu ms] SW1 -> Chime: Radar PDC (45 cm)\r\n", (unsigned long) ms);
                    }
                    else if (2U == demo_idx)
                    {
                        audio_dsp_trigger_chime(CHIME_SEATBELT, 0U);
                        bsp_uart_printf("[%lu ms] SW1 -> Chime: Seatbelt Chord\r\n", (unsigned long) ms);
                    }
                    else
                    {
                        audio_dsp_trigger_chime(CHIME_TURN, 0U);
                        bsp_uart_printf("[%lu ms] SW1 -> Chime: Turn Signal Tick\r\n", (unsigned long) ms);
                    }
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
            s_last_activity_ms = msg.rx_tick_ms;

            if (uds_server_on_can_rx(msg.id, msg.data, msg.dlc, msg.rx_tick_ms))
            {
                /* UDS 写入参数后实时同步到 DSP 引擎 */
                nvm_data_t nvm;
                drv_nvm_get(&nvm);
                audio_dsp_set_config((audio_eq_preset_t) nvm.eq_preset, (0U != nvm.svc_enable), false);
            }
            else if (can_matrix_process_rx(msg.id, msg.data, msg.dlc, msg.rx_tick_ms))
            {
                rx_log_div++;
                if (0U == (rx_log_div % 20U))
                {
                    can_vehicle_state_t st;
                    can_matrix_get_state(&st);
                    bsp_uart_printf("[%lu ms] CAN RX | Spd=%u.%u km/h Turn=%u Belt=%u | Radar=%u cm Alert=%u EQ=%u\r\n",
                                    (unsigned long) msg.rx_tick_ms,
                                    (unsigned int) (st.speed_0p1_kmh / 10U),
                                    (unsigned int) (st.speed_0p1_kmh % 10U),
                                    (unsigned int) st.turn_signal,
                                    (unsigned int) st.seatbelt_unbuckled,
                                    (unsigned int) st.radar_dist_cm,
                                    (unsigned int) st.adas_alert_level,
                                    (unsigned int) st.eq_preset_req);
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

    TickType_t last_wake  = xTaskGetTickCount();
    uint8_t    alive_cnt  = 0U;
    uint32_t   tick_100ms = 0U;

    for (;;)
    {
        tick_100ms++;

        can_vehicle_state_t vstate;
        drv_can_stats_t     cstats;
        audio_dsp_status_t  astatus;
        can_matrix_get_state(&vstate);
        drv_can_get_stats(&cstats);
        audio_dsp_get_status(&astatus);

        /* 同步实时麦克风噪底给 UDS 0x22 0x0101 */
        uds_server_set_runtime_info((uint8_t) drv_power_get_last_wakeup(), astatus.ambient_dbfs);

        /* CAN 实车信号联动触发车载提示音（当收到有效 CAN 帧且未超时） */
        if (vstate.bcm_ever_rx && (!vstate.bcm_timeout))
        {
            if ((vstate.adas_alert_level >= 3U) && (0U == (tick_100ms % 4U)))
            {
                audio_dsp_trigger_chime(CHIME_ADAS, 0U);
            }
            if ((vstate.turn_signal > 0U) && (0U == (tick_100ms % 5U)))
            {
                audio_dsp_trigger_chime(CHIME_TURN, 0U);
            }
            else if (vstate.seatbelt_unbuckled && (0U == (tick_100ms % 15U)))
            {
                audio_dsp_trigger_chime(CHIME_SEATBELT, 0U);
            }
            else if (vstate.adas_ever_rx && (vstate.radar_dist_cm < 120U) && (0U == (tick_100ms % 6U)))
            {
                audio_dsp_trigger_chime(CHIME_RADAR, vstate.radar_dist_cm);
            }
        }

        can_audio_status_t status;
        status.active_chime_type  = (uint8_t) astatus.active_chime;
        status.node_state         = vstate.bcm_timeout ? CAN_NODE_STATE_BCM_TIMEOUT : CAN_NODE_STATE_NORMAL;
        status.bcm_timeout_flag   = vstate.bcm_timeout;
        status.current_gain_db    = astatus.svc_gain_db;
        status.ambient_noise_dbfs = astatus.ambient_dbfs;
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

    audio_dsp_init();
    audio_dsp_set_config((audio_eq_preset_t) nvm.eq_preset, (0U != nvm.svc_enable), false);
    bool aud_ok = drv_audio_init(audio_dsp_process_block) && drv_audio_start();
    bsp_uart_printf("drv_audio_init (SSIE0 Full-Duplex 16.3kHz + DSP): %s\r\n", aud_ok ? "OK" : "FAIL");
    bsp_uart_printf("Hint: Press SW1 to play 4 chimes | Press SW2 to enter Standby\r\n");

    /* 上电自动播一声柔和安全带欢迎音，直观验证喇叭发声与防 Pop */
    vTaskDelay(pdMS_TO_TICKS(200U));
    audio_dsp_trigger_chime(CHIME_SEATBELT, 0U);

    s_last_activity_ms = (uint32_t) (xTaskGetTickCount() * portTICK_PERIOD_MS);

    (void) xTaskCreate(key_scan_task, "key_scan", 512U,  NULL, tskIDLE_PRIORITY + 2U, NULL);
    (void) xTaskCreate(can_rx_task,   "can_rx",   1024U, NULL, tskIDLE_PRIORITY + 3U, NULL);
    (void) xTaskCreate(can_tx_task,   "can_tx",   512U,  NULL, tskIDLE_PRIORITY + 3U, NULL);

    uint32_t beat = 0U;
    for (;;)
    {
        uint32_t now_ms = (uint32_t) (xTaskGetTickCount() * portTICK_PERIOD_MS);
        bool idle_timeout = ((now_ms - s_last_activity_ms) >= CAN_IDLE_SLEEP_MS);

        if ((s_manual_sleep || idle_timeout) && (!uds_server_is_extended_session()) && (!audio_dsp_is_playing()))
        {
            s_manual_sleep = false;
            bsp_uart_printf("[%lu ms] Entering Software Standby (Amp muted, wake: SW1/CAN/RTC %us)...\r\n",
                            (unsigned long) now_ms,
                            (unsigned int) RTC_WAKE_PERIOD_SEC);
            vTaskDelay(pdMS_TO_TICKS(30U));

            drv_wakeup_src_t src = drv_power_enter_standby(RTC_WAKE_PERIOD_SEC);
            uint32_t wake_ms = (uint32_t) (xTaskGetTickCount() * portTICK_PERIOD_MS);
            s_last_activity_ms = wake_ms;
            bsp_uart_printf("[%lu ms] Woke up from Standby! Source = %s (code=%u)\r\n",
                            (unsigned long) wake_ms,
                            drv_power_wakeup_name(src),
                            (unsigned int) src);
        }

        bsp_led_toggle(BSP_LED1);
        beat++;

        if (0U == (beat % 4U))
        {
            drv_audio_perf_t   perf;
            audio_dsp_status_t ast;
            drv_audio_get_perf(&perf);
            audio_dsp_get_status(&ast);

            /* 每块 7851 us，CPU 负载千分比 = avg_dsp_us * 1000 / 7851 */
            uint32_t cpu_x10 = (perf.avg_dsp_us * 1000U) / 7851U;
            bsp_uart_printf("[%lu ms] Audio | Blk=%lu Err=%lu(0x%lX) | DSP=%lu/%lu us (CPU %lu.%lu%%) | Mic=%d/%d dBFS SVC=+%ddB Gate=%lu\r\n",
                            (unsigned long) now_ms,
                            (unsigned long) perf.dma_blocks,
                            (unsigned long) perf.i2s_err_count,
                            (unsigned long) perf.last_err_code,
                            (unsigned long) perf.avg_dsp_us,
                            (unsigned long) perf.max_dsp_us,
                            (unsigned long) (cpu_x10 / 10U),
                            (unsigned long) (cpu_x10 % 10U),
                            (int) ast.instant_dbfs,
                            (int) ast.ambient_dbfs,
                            (int) ast.svc_gain_db,
                            (unsigned long) ast.svc_gate_frozen);
        }

        vTaskDelay(pdMS_TO_TICKS(HEARTBEAT_PERIOD_MS));
    }
}
