#include "app/app_m1_demo.h"

#include "FreeRTOS.h"
#include "task.h"
#include "bsp_api.h"

#include "bsp/bsp_board.h"
#include "bsp/bsp_uart_log.h"

#define KEY_SCAN_PERIOD_MS  (20U)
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

            /* 20 ms 采样周期自带消抖，检测从未按下到按下的上升沿事件 */
            if (now && (!prev_state[i]))
            {
                uint32_t ms = (uint32_t) (xTaskGetTickCount() * portTICK_PERIOD_MS);
                if (BSP_KEY_SW1 == (bsp_key_t) i)
                {
                    bsp_led_toggle(BSP_LED2);
                    bsp_uart_log_printf("[%lu ms] SW1 pressed -> LED2 toggled\r\n", (unsigned long) ms);
                }
                else
                {
                    bsp_led_toggle(BSP_LED3);
                    bsp_uart_log_printf("[%lu ms] SW2 pressed -> LED3 toggled\r\n", (unsigned long) ms);
                }
            }
            prev_state[i] = now;
        }

        vTaskDelay(pdMS_TO_TICKS(KEY_SCAN_PERIOD_MS));
    }
}

void app_m1_demo_run(void)
{
    bsp_board_init();
    (void) bsp_uart_log_init();

    uint32_t iclk_hz  = R_FSP_SystemClockHzGet(FSP_PRIV_CLOCK_ICLK);
    uint32_t pclka_hz = R_FSP_SystemClockHzGet(FSP_PRIV_CLOCK_PCLKA);
    uint32_t pclkb_hz = R_FSP_SystemClockHzGet(FSP_PRIV_CLOCK_PCLKB);

    bsp_uart_log_printf("\r\n========================================\r\n");
    bsp_uart_log_printf(" ra6m4-audio | M1 Bring-up (R7FA6M4AF)\r\n");
    bsp_uart_log_printf(" ICLK  : %lu Hz\r\n", (unsigned long) iclk_hz);
    bsp_uart_log_printf(" PCLKA : %lu Hz\r\n", (unsigned long) pclka_hz);
    bsp_uart_log_printf(" PCLKB : %lu Hz\r\n", (unsigned long) pclkb_hz);
    bsp_uart_log_printf(" Heap  : %u B free\r\n", (unsigned int) xPortGetFreeHeapSize());
    bsp_uart_log_printf("========================================\r\n");

    BaseType_t ret = xTaskCreate(key_scan_task,
                                 "key_scan",
                                 512U,
                                 NULL,
                                 tskIDLE_PRIORITY + 2U,
                                 NULL);
    bsp_uart_log_printf("key_scan_task create: %s\r\n", (pdPASS == ret) ? "OK" : "FAIL");

    uint32_t beat = 0U;
    for (;;)
    {
        bsp_led_toggle(BSP_LED1);
        beat++;

        if (0U == (beat % 10U))
        {
            uint32_t ms = (uint32_t) (xTaskGetTickCount() * portTICK_PERIOD_MS);
            bsp_uart_log_printf("[%lu ms] Heartbeat #%lu | FreeHeap=%u B (Min=%u B)\r\n",
                                (unsigned long) ms,
                                (unsigned long) (beat / 10U),
                                (unsigned int) xPortGetFreeHeapSize(),
                                (unsigned int) xPortGetMinimumEverFreeHeapSize());
        }

        vTaskDelay(pdMS_TO_TICKS(HEARTBEAT_PERIOD_MS));
    }
}
