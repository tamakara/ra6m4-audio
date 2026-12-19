#ifndef DRV_CAN_H_
#define DRV_CAN_H_

#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    uint32_t id;
    uint8_t  dlc;
    uint8_t  data[8];
    uint32_t rx_tick_ms;
} drv_can_msg_t;

typedef struct
{
    uint32_t rx_count;
    uint32_t tx_count;
    uint32_t rx_drop_count;
    uint32_t bus_err_count;
} drv_can_stats_t;

/**
 * @brief 初始化 CAN0 (500 kbps) 及收发同步队列，并拉低 CAN_STB 进入正常收发模式
 */
bool drv_can_init(void);

/**
 * @brief 控制 TJA1042 STB 引脚：standby=false 正常收发，true 进入低功耗待机监听
 */
void drv_can_set_standby(bool standby);

/**
 * @brief 线程安全发送一帧标准 11-bit CAN 数据帧
 */
bool drv_can_send(uint32_t std_id, const uint8_t *data, uint8_t dlc, uint32_t timeout_ms);

/**
 * @brief 从接收队列阻塞读取一帧 CAN 报文
 */
bool drv_can_recv(drv_can_msg_t *out_msg, uint32_t timeout_ms);

/**
 * @brief 读取 CAN 收发与错误统计信息
 */
void drv_can_get_stats(drv_can_stats_t *out_stats);

/**
 * @brief 休眠前关闭 CAN0 硬件控制器（停重发/清错误中断/省电），唤醒后重新打开
 */
void drv_can_suspend(void);
void drv_can_resume(void);

#endif /* DRV_CAN_H_ */
