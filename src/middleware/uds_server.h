#ifndef UDS_SERVER_H_
#define UDS_SERVER_H_

#include <stdbool.h>
#include <stdint.h>

#define UDS_CAN_RX_ID (0x700U)
#define UDS_CAN_TX_ID (0x708U)

void uds_server_init(void);

/**
 * @brief 处理收到的 CAN 帧，若 ID == 0x700 则由 ISO-TP/UDS 消费并返回 true
 */
bool uds_server_on_can_rx(uint32_t id, const uint8_t *data, uint8_t dlc, uint32_t now_ms);

/**
 * @brief 周期轮询（5~10 ms），驱动 ISO-TP 多帧发送及 UDS S3 会话超时回退
 */
void uds_server_poll(uint32_t now_ms);

/**
 * @brief 更新实时诊断读数（供 0x22 0x0101 查询）
 */
void uds_server_set_runtime_info(uint8_t wakeup_source, int8_t ambient_noise_dbfs);

/**
 * @brief 判断当前是否处于非默认诊断会话（M4 休眠锁止依据）
 */
bool uds_server_is_extended_session(void);

#endif /* UDS_SERVER_H_ */
