#include "bsp/bsp_uart.h"

#include <stdarg.h>
#include <stdio.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "hal_data.h"

#define BSP_UART_BUF_SIZE   (256U)
#define BSP_UART_TIMEOUT_MS (100U)

static SemaphoreHandle_t s_uart_mutex  = NULL;
static SemaphoreHandle_t s_tx_done_sem = NULL;
static char              s_tx_buf[BSP_UART_BUF_SIZE];
static bool              s_initialized = false;

/**
 * @brief RASC 配置的 SCI9 串口中断回调函数（名称须与 Stacks 中 Callback 一致）
 */
void uart9_callback(uart_callback_args_t *p_args)
{
    if (NULL == p_args)
    {
        return;
    }

    if (UART_EVENT_TX_COMPLETE == p_args->event)
    {
        if (NULL != s_tx_done_sem)
        {
            BaseType_t higher_prio_woken = pdFALSE;
            (void) xSemaphoreGiveFromISR(s_tx_done_sem, &higher_prio_woken);
            portYIELD_FROM_ISR(higher_prio_woken);
        }
    }
}

bool bsp_uart_init(void)
{
    if (s_initialized)
    {
        return true;
    }

    s_uart_mutex  = xSemaphoreCreateMutex();
    s_tx_done_sem = xSemaphoreCreateBinary();
    if ((NULL == s_uart_mutex) || (NULL == s_tx_done_sem))
    {
        return false;
    }

    fsp_err_t err = g_uart9.p_api->open(g_uart9.p_ctrl, g_uart9.p_cfg);
    if (FSP_SUCCESS != err)
    {
        return false;
    }

    s_initialized = true;
    return true;
}

void bsp_uart_printf(const char *fmt, ...)
{
    if ((!s_initialized) || (NULL == fmt))
    {
        return;
    }

    if (pdTRUE != xSemaphoreTake(s_uart_mutex, pdMS_TO_TICKS(BSP_UART_TIMEOUT_MS)))
    {
        return;
    }

    va_list args;
    va_start(args, fmt);
    int len = vsnprintf(s_tx_buf, sizeof(s_tx_buf), fmt, args);
    va_end(args);

    if (len > 0)
    {
        uint32_t tx_len = (uint32_t) len;
        if (tx_len >= sizeof(s_tx_buf))
        {
            tx_len = sizeof(s_tx_buf) - 1U;
        }

        /* 清空可能残留的信号量计数，防止误判发送完成 */
        (void) xSemaphoreTake(s_tx_done_sem, 0);

        if (FSP_SUCCESS == g_uart9.p_api->write(g_uart9.p_ctrl, (const uint8_t *) s_tx_buf, tx_len))
        {
            (void) xSemaphoreTake(s_tx_done_sem, pdMS_TO_TICKS(BSP_UART_TIMEOUT_MS));
        }
    }

    (void) xSemaphoreGive(s_uart_mutex);
}

void bsp_uart_suspend(void)
{
    if (s_initialized)
    {
        (void) g_uart9.p_api->close(g_uart9.p_ctrl);
    }
}

void bsp_uart_resume(void)
{
    if (s_initialized)
    {
        (void) g_uart9.p_api->open(g_uart9.p_ctrl, g_uart9.p_cfg);
    }
}
