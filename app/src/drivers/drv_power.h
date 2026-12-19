#ifndef DRV_POWER_H_
#define DRV_POWER_H_

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    DRV_WAKEUP_NONE = 0U,
    DRV_WAKEUP_SW1  = 1U, /* P005 / IRQ10 按键唤醒 */
    DRV_WAKEUP_CAN  = 2U, /* P101 / IRQ1  CAN 总线唤醒 */
    DRV_WAKEUP_RTC  = 3U  /* 32.768 kHz RTC 定时唤醒 */
} drv_wakeup_src_t;

/**
 * @brief 初始化 LPM、SW1/CAN 外部唤醒中断与 32.768 kHz RTC
 */
bool drv_power_init(void);

/**
 * @brief 进入 RA6M4 Software Standby 休眠，支持 SW1 / CAN RX / RTC 三源唤醒
 * @param rtc_wake_sec  RTC 定时唤醒秒数（1..59，传 0 表示不启用本次 RTC 定时唤醒）
 * @return 本次实际触发唤醒的源
 */
drv_wakeup_src_t drv_power_enter_standby(uint32_t rtc_wake_sec);

/**
 * @brief 获取最近一次唤醒源及人类可读名称
 */
drv_wakeup_src_t drv_power_get_last_wakeup(void);
const char      *drv_power_wakeup_name(drv_wakeup_src_t src);

#endif /* DRV_POWER_H_ */
