#include "middleware/isotp.h"

#include <string.h>

#define ISOTP_PCI_SF (0x00U)
#define ISOTP_PCI_FF (0x10U)
#define ISOTP_PCI_CF (0x20U)
#define ISOTP_PCI_FC (0x30U)

#define ISOTP_FC_CTS (0x00U)
#define ISOTP_FC_WT  (0x01U)
#define ISOTP_FC_OVF (0x02U)

#define ISOTP_RX_TIMEOUT_MS (1000U) /* N_Cr */
#define ISOTP_TX_TIMEOUT_MS (1000U) /* N_Bs */
#define ISOTP_DEFAULT_BS    (0U)    /* 0 = 不限制块大小 */
#define ISOTP_DEFAULT_STMIN (5U)    /* 5 ms */

static void isotp_send_fc(isotp_ctx_t *ctx, uint8_t flow_status)
{
    uint8_t frame[8];
    memset(frame, ISOTP_PAD_BYTE, sizeof(frame));
    frame[0] = (uint8_t) (ISOTP_PCI_FC | (flow_status & 0x0FU));
    frame[1] = ISOTP_DEFAULT_BS;
    frame[2] = ISOTP_DEFAULT_STMIN;
    (void) ctx->can_tx(ctx->tx_id, frame, 8U);
}

void isotp_init(isotp_ctx_t *ctx,
                uint32_t rx_id,
                uint32_t tx_id,
                isotp_can_tx_fn_t can_tx,
                isotp_rx_done_fn_t on_rx_done)
{
    if (NULL == ctx)
    {
        return;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->rx_id      = rx_id;
    ctx->tx_id      = tx_id;
    ctx->can_tx     = can_tx;
    ctx->on_rx_done = on_rx_done;
}

bool isotp_on_can_rx(isotp_ctx_t *ctx, uint32_t id, const uint8_t *data, uint8_t dlc, uint32_t now_ms)
{
    if ((NULL == ctx) || (NULL == data) || (id != ctx->rx_id) || (dlc < 2U))
    {
        return false;
    }

    uint8_t pci_type = (uint8_t) (data[0] & 0xF0U);

    switch (pci_type)
    {
        case ISOTP_PCI_SF:
        {
            uint8_t sf_len = (uint8_t) (data[0] & 0x0FU);
            if ((sf_len >= 1U) && (sf_len <= 7U) && ((uint8_t) (sf_len + 1U) <= dlc))
            {
                ctx->rx_active = false;
                if (NULL != ctx->on_rx_done)
                {
                    ctx->on_rx_done(&data[1], sf_len);
                }
            }
            break;
        }

        case ISOTP_PCI_FF:
        {
            if (dlc < 8U)
            {
                break;
            }
            uint16_t total_len = (uint16_t) ((((uint16_t) (data[0] & 0x0FU)) << 8U) | data[1]);
            if ((total_len < 8U) || (total_len > ISOTP_MAX_PDU_LEN))
            {
                isotp_send_fc(ctx, ISOTP_FC_OVF);
                ctx->rx_active = false;
                break;
            }

            memcpy(ctx->rx_buf, &data[2], 6U);
            ctx->rx_expected_len = total_len;
            ctx->rx_offset       = 6U;
            ctx->rx_next_sn      = 1U;
            ctx->rx_last_ms      = now_ms;
            ctx->rx_active       = true;
            isotp_send_fc(ctx, ISOTP_FC_CTS);
            break;
        }

        case ISOTP_PCI_CF:
        {
            if (!ctx->rx_active)
            {
                break;
            }
            uint8_t sn = (uint8_t) (data[0] & 0x0FU);
            if (sn != ctx->rx_next_sn)
            {
                ctx->rx_active = false;
                break;
            }

            uint16_t remain = (uint16_t) (ctx->rx_expected_len - ctx->rx_offset);
            uint16_t avail  = (uint16_t) (dlc - 1U);
            uint16_t copy_n = (remain < avail) ? remain : avail;
            memcpy(&ctx->rx_buf[ctx->rx_offset], &data[1], copy_n);

            ctx->rx_offset  = (uint16_t) (ctx->rx_offset + copy_n);
            ctx->rx_next_sn = (uint8_t) ((ctx->rx_next_sn + 1U) & 0x0FU);
            ctx->rx_last_ms = now_ms;

            if (ctx->rx_offset >= ctx->rx_expected_len)
            {
                ctx->rx_active = false;
                if (NULL != ctx->on_rx_done)
                {
                    ctx->on_rx_done(ctx->rx_buf, ctx->rx_expected_len);
                }
            }
            break;
        }

        case ISOTP_PCI_FC:
        {
            if ((!ctx->tx_active) || (!ctx->tx_wait_fc) || (dlc < 3U))
            {
                break;
            }
            uint8_t fs = (uint8_t) (data[0] & 0x0FU);
            if (ISOTP_FC_CTS == fs)
            {
                ctx->tx_bs_cfg  = data[1];
                ctx->tx_bs_rem  = data[1];
                ctx->tx_stmin_ms = (data[2] <= 127U) ? data[2] : 1U;
                ctx->tx_wait_fc = false;
                ctx->tx_last_ms = now_ms;
            }
            else if (ISOTP_FC_WT == fs)
            {
                ctx->tx_last_ms = now_ms;
            }
            else
            {
                ctx->tx_active  = false;
                ctx->tx_wait_fc = false;
            }
            break;
        }

        default:
            break;
    }

    return true;
}

bool isotp_send(isotp_ctx_t *ctx, const uint8_t *pdu, uint16_t len, uint32_t now_ms)
{
    if ((NULL == ctx) || (NULL == pdu) || (NULL == ctx->can_tx) || (0U == len) || (len > ISOTP_MAX_PDU_LEN))
    {
        return false;
    }

    uint8_t frame[8];
    memset(frame, ISOTP_PAD_BYTE, sizeof(frame));

    if (len <= 7U)
    {
        frame[0] = (uint8_t) (ISOTP_PCI_SF | (len & 0x0FU));
        memcpy(&frame[1], pdu, len);
        return ctx->can_tx(ctx->tx_id, frame, 8U);
    }

    /* 多帧首帧 FF */
    memcpy(ctx->tx_buf, pdu, len);
    ctx->tx_total_len = len;
    ctx->tx_offset    = 6U;
    ctx->tx_next_sn   = 1U;
    ctx->tx_active    = true;
    ctx->tx_wait_fc   = true;
    ctx->tx_last_ms   = now_ms;

    frame[0] = (uint8_t) (ISOTP_PCI_FF | ((len >> 8U) & 0x0FU));
    frame[1] = (uint8_t) (len & 0xFFU);
    memcpy(&frame[2], pdu, 6U);

    if (!ctx->can_tx(ctx->tx_id, frame, 8U))
    {
        ctx->tx_active  = false;
        ctx->tx_wait_fc = false;
        return false;
    }

    return true;
}

void isotp_poll(isotp_ctx_t *ctx, uint32_t now_ms)
{
    if (NULL == ctx)
    {
        return;
    }

    if (ctx->rx_active && ((now_ms - ctx->rx_last_ms) >= ISOTP_RX_TIMEOUT_MS))
    {
        ctx->rx_active = false;
    }

    if (!ctx->tx_active)
    {
        return;
    }

    if (ctx->tx_wait_fc)
    {
        if ((now_ms - ctx->tx_last_ms) >= ISOTP_TX_TIMEOUT_MS)
        {
            ctx->tx_active  = false;
            ctx->tx_wait_fc = false;
        }
        return;
    }

    if ((now_ms - ctx->tx_last_ms) < (uint32_t) ctx->tx_stmin_ms)
    {
        return;
    }

    uint8_t frame[8];
    memset(frame, ISOTP_PAD_BYTE, sizeof(frame));

    uint16_t remain = (uint16_t) (ctx->tx_total_len - ctx->tx_offset);
    uint16_t chunk  = (remain > 7U) ? 7U : remain;

    frame[0] = (uint8_t) (ISOTP_PCI_CF | (ctx->tx_next_sn & 0x0FU));
    memcpy(&frame[1], &ctx->tx_buf[ctx->tx_offset], chunk);

    if (!ctx->can_tx(ctx->tx_id, frame, 8U))
    {
        ctx->tx_active = false;
        return;
    }

    ctx->tx_offset  = (uint16_t) (ctx->tx_offset + chunk);
    ctx->tx_next_sn = (uint8_t) ((ctx->tx_next_sn + 1U) & 0x0FU);
    ctx->tx_last_ms = now_ms;

    if (ctx->tx_offset >= ctx->tx_total_len)
    {
        ctx->tx_active = false;
        return;
    }

    if (ctx->tx_bs_cfg > 0U)
    {
        ctx->tx_bs_rem--;
        if (0U == ctx->tx_bs_rem)
        {
            ctx->tx_wait_fc = true;
        }
    }
}
