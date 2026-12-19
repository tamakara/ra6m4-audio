#ifndef ISOTP_H_
#define ISOTP_H_

#include <stdbool.h>
#include <stdint.h>

#define ISOTP_MAX_PDU_LEN (256U)
#define ISOTP_PAD_BYTE    (0x55U)

typedef bool (*isotp_can_tx_fn_t)(uint32_t std_id, const uint8_t *data, uint8_t dlc);
typedef void (*isotp_rx_done_fn_t)(const uint8_t *pdu, uint16_t len);

typedef struct
{
    uint32_t           rx_id;
    uint32_t           tx_id;
    isotp_can_tx_fn_t  can_tx;
    isotp_rx_done_fn_t on_rx_done;

    /* RX 多帧重组状态 */
    bool     rx_active;
    uint16_t rx_expected_len;
    uint16_t rx_offset;
    uint8_t  rx_next_sn;
    uint32_t rx_last_ms;
    uint8_t  rx_buf[ISOTP_MAX_PDU_LEN];

    /* TX 多帧流控状态 */
    bool     tx_active;
    bool     tx_wait_fc;
    uint16_t tx_total_len;
    uint16_t tx_offset;
    uint8_t  tx_next_sn;
    uint8_t  tx_bs_rem;
    uint8_t  tx_bs_cfg;
    uint8_t  tx_stmin_ms;
    uint32_t tx_last_ms;
    uint8_t  tx_buf[ISOTP_MAX_PDU_LEN];
} isotp_ctx_t;

void isotp_init(isotp_ctx_t *ctx,
                uint32_t rx_id,
                uint32_t tx_id,
                isotp_can_tx_fn_t can_tx,
                isotp_rx_done_fn_t on_rx_done);

/**
 * @brief 喂入收到的 CAN 帧（仅处理 id == ctx->rx_id）
 */
bool isotp_on_can_rx(isotp_ctx_t *ctx, uint32_t id, const uint8_t *data, uint8_t dlc, uint32_t now_ms);

/**
 * @brief 发送完整 UDS PDU（<=7B 自动走单帧 SF，>7B 自动走 FF + 等待 FC + 连续发送 CF）
 */
bool isotp_send(isotp_ctx_t *ctx, const uint8_t *pdu, uint16_t len, uint32_t now_ms);

/**
 * @brief 周期轮询（建议 5~10 ms 调用一次，处理多帧 CF 发送节拍及 N_Cr / N_Bs 超时复位）
 */
void isotp_poll(isotp_ctx_t *ctx, uint32_t now_ms);

#endif /* ISOTP_H_ */
