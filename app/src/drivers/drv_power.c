#include "drivers/drv_power.h"

#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "hal_data.h"

#include "bsp/bsp_io.h"
#include "bsp/bsp_uart.h"
#include "drivers/drv_audio.h"
#include "drivers/drv_can.h"

static volatile drv_wakeup_src_t s_last_wakeup = DRV_WAKEUP_NONE;
static bool                      s_inited      = false;

void irq_sw1_callback(external_irq_callback_args_t *p_args)
{
    FSP_PARAMETER_NOT_USED(p_args);
    if (DRV_WAKEUP_NONE == s_last_wakeup)
    {
        s_last_wakeup = DRV_WAKEUP_SW1;
    }
}

void irq_can_wake_callback(external_irq_callback_args_t *p_args)
{
    FSP_PARAMETER_NOT_USED(p_args);
    if (DRV_WAKEUP_NONE == s_last_wakeup)
    {
        s_last_wakeup = DRV_WAKEUP_CAN;
    }
}

void rtc_callback(rtc_callback_args_t *p_args)
{
    if ((NULL != p_args) && (RTC_EVENT_ALARM_IRQ == p_args->event))
    {
        if (DRV_WAKEUP_NONE == s_last_wakeup)
        {
            s_last_wakeup = DRV_WAKEUP_RTC;
        }
    }
}

bool drv_power_init(void)
{
    if (s_inited)
    {
        return true;
    }

    if (FSP_SUCCESS != g_lpm0.p_api->open(g_lpm0.p_ctrl, g_lpm0.p_cfg))
    {
        return false;
    }

    if (FSP_SUCCESS != g_irq_sw1.p_api->open(g_irq_sw1.p_ctrl, g_irq_sw1.p_cfg))
    {
        return false;
    }

    if (FSP_SUCCESS != g_irq_can_wake.p_api->open(g_irq_can_wake.p_ctrl, g_irq_can_wake.p_cfg))
    {
        return false;
    }

    /* 正常运行时关闭唤醒中断，仅在进入 Standby 前开启 */
    (void) g_irq_sw1.p_api->disable(g_irq_sw1.p_ctrl);
    (void) g_irq_can_wake.p_api->disable(g_irq_can_wake.p_ctrl);

    if (FSP_SUCCESS != g_rtc0.p_api->open(g_rtc0.p_ctrl, g_rtc0.p_cfg))
    {
        return false;
    }

    /* 设定初始基准时间并启动 Sub-Clock (32.768 kHz) 计数 */
    (void) g_rtc0.p_api->clockSourceSet(g_rtc0.p_ctrl);
    rtc_time_t init_time;
    memset(&init_time, 0, sizeof(init_time));
    init_time.tm_year = 126; /* 2026 */
    init_time.tm_mon  = 11;  /* Dec */
    init_time.tm_mday = 19;
    init_time.tm_hour = 0;
    init_time.tm_min  = 0;
    init_time.tm_sec  = 0;
    (void) g_rtc0.p_api->calendarTimeSet(g_rtc0.p_ctrl, &init_time);

    s_inited = true;
    return true;
}

static void rtc_arm_alarm_after_sec(uint32_t sec_delay)
{
    rtc_alarm_time_t alarm;
    memset(&alarm, 0, sizeof(alarm));
    alarm.channel = RTC_ALARM_CHANNEL_0;

    if (0U == sec_delay)
    {
        (void) g_rtc0.p_api->calendarAlarmSet(g_rtc0.p_ctrl, &alarm);
        return;
    }

    rtc_time_t now;
    memset(&now, 0, sizeof(now));
    (void) g_rtc0.p_api->calendarTimeGet(g_rtc0.p_ctrl, &now);

    uint32_t total_sec = (uint32_t) now.tm_sec + sec_delay;
    uint32_t total_min = (uint32_t) now.tm_min + (total_sec / 60U);
    uint32_t total_hr  = (uint32_t) now.tm_hour + (total_min / 60U);

    alarm.time         = now;
    alarm.time.tm_sec  = (int) (total_sec % 60U);
    alarm.time.tm_min  = (int) (total_min % 60U);
    alarm.time.tm_hour = (int) (total_hr % 24U);
    alarm.sec_match    = true;
    alarm.min_match    = true;
    alarm.hour_match   = true;

    (void) g_rtc0.p_api->calendarAlarmSet(g_rtc0.p_ctrl, &alarm);
}

drv_wakeup_src_t drv_power_enter_standby(uint32_t rtc_wake_sec)
{
    if (!s_inited)
    {
        return DRV_WAKEUP_NONE;
    }

    /* 1. 熄灭板载指示灯，安全静音关停音频 SSIE0/GPT1，关闭 CAN0/UART9 并让 TJA1042 进 Standby */
    bsp_led_set(BSP_LED1, false);
    bsp_led_set(BSP_LED2, false);
    bsp_led_set(BSP_LED3, false);
    drv_audio_suspend();
    drv_can_suspend();
    drv_can_set_standby(true);
    bsp_uart_suspend();

    /* 2. 挂起 FreeRTOS 调度器并暂停 SysTick，同时清掉挂起的 SysTick 中断标志 */
    vTaskSuspendAll();
    uint32_t systick_ctrl_bak = SysTick->CTRL;
    SysTick->CTRL &= ~(SysTick_CTRL_TICKINT_Msk | SysTick_CTRL_ENABLE_Msk);
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;

    /* 3. 配置三源唤醒（SW1 IRQ10 / CAN IRQ1 / RTC Alarm），先清挂起标志再使能 */
    s_last_wakeup = DRV_WAKEUP_NONE;
    rtc_arm_alarm_after_sec(rtc_wake_sec);
    R_BSP_IrqClearPending(g_irq_sw1_cfg.irq);
    R_BSP_IrqClearPending(g_irq_can_wake_cfg.irq);
    (void) g_irq_sw1.p_api->enable(g_irq_sw1.p_ctrl);
    (void) g_irq_can_wake.p_api->enable(g_irq_can_wake.p_ctrl);

    /* 4. 进入 RA6M4 Software Standby（主时钟与 PLL 全停，等待唤醒中断返回） */
    (void) g_lpm0.p_api->lowPowerModeEnter(g_lpm0.p_ctrl);

    /* 5. 唤醒后立刻关闭唤醒门铃与本次 RTC 闹钟，恢复外设与 FreeRTOS */
    (void) g_irq_sw1.p_api->disable(g_irq_sw1.p_ctrl);
    (void) g_irq_can_wake.p_api->disable(g_irq_can_wake.p_ctrl);
    rtc_arm_alarm_after_sec(0U);

    SysTick->CTRL = systick_ctrl_bak;
    (void) xTaskResumeAll();

    bsp_uart_resume();
    drv_can_resume();
    drv_audio_resume();
    return s_last_wakeup;
}

drv_wakeup_src_t drv_power_get_last_wakeup(void)
{
    return s_last_wakeup;
}

const char *drv_power_wakeup_name(drv_wakeup_src_t src)
{
    switch (src)
    {
        case DRV_WAKEUP_SW1: return "SW1_IRQ10";
        case DRV_WAKEUP_CAN: return "CAN_IRQ1";
        case DRV_WAKEUP_RTC: return "RTC_ALARM";
        default:             return "NONE";
    }
}
