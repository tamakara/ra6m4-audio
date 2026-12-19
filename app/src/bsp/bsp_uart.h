#ifndef BSP_UART_H_
#define BSP_UART_H_

#include <stdbool.h>

/**
 * @brief 初始化板载调试串口 SCI9 (P109 TX / P110 RX, 115200 8N1) 及日志同步原语
 * @return true 初始化成功，false 失败
 */
bool bsp_uart_init(void);

/**
 * @brief 线程安全的格式化串口输出（中断发送 + 信号量等待，不死等 CPU）
 * @note  仅限 FreeRTOS 任务上下文调用，禁止在 ISR 中调用
 */
void bsp_uart_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/**
 * @brief 休眠前关闭 SCI9 硬件外设（省电并避免中断打断 Standby），唤醒后重新打开
 */
void bsp_uart_suspend(void);
void bsp_uart_resume(void);

#endif /* BSP_UART_H_ */
