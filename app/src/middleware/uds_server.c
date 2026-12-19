#include "middleware/uds_server.h"

#include <string.h>

#include "drivers/drv_can.h"
#include "drivers/drv_nvm.h"
#include "middleware/isotp.h"
#include "bsp/bsp_uart.h"

/* UDS 服务 ID (ISO 14229) */
#define UDS_SID_SESSION_CTRL   (0x10U)
#define UDS_SID_CLEAR_DTC      (0x14U)
#define UDS_SID_READ_DID       (0x22U)
#define UDS_SID_SEC_ACCESS     (0x27U)
#define UDS_SID_WRITE_DID      (0x2EU)
#define UDS_SID_TESTER_PRESENT (0x3EU)
#define UDS_SID_NEG_RESP       (0x7FU)

/* 标准 NRC 负响应码 */
#define UDS_NRC_SERVICE_NOT_SUPPORTED          (0x11U)
#define UDS_NRC_SUBFUNC_NOT_SUPPORTED          (0x12U)
#define UDS_NRC_INCORRECT_MSG_LEN              (0x13U)
#define UDS_NRC_CONDITIONS_NOT_CORRECT         (0x22U)
#define UDS_NRC_REQUEST_OUT_OF_RANGE           (0x31U)
#define UDS_NRC_SECURITY_ACCESS_DENIED         (0x33U)
#define UDS_NRC_INVALID_KEY                    (0x35U)
#define UDS_NRC_EXCEED_NUMBER_OF_ATTEMPTS      (0x36U)
#define UDS_NRC_REQUIRED_TIME_DELAY_NOT_EXPIRE (0x37U)
#define UDS_NRC_SERVICE_NOT_SUPP_IN_SESSION    (0x7FU)

#define UDS_S3_TIMEOUT_MS         (5000U)
#define UDS_SEC_PENALTY_MS        (10000U)
#define UDS_SEC_MAX_ATTEMPTS      (3U)

#define UDS_FW_VERSION_STR        "RA6M4-AUDIO-v1.0.0-2026"

typedef enum
{
    UDS_SESSION_DEFAULT  = 0x01U,
    UDS_SESSION_EXTENDED = 0x03U
} uds_session_t;

static isotp_ctx_t   s_isotp;
static uds_session_t s_session           = UDS_SESSION_DEFAULT;
static uint32_t      s_last_activity_ms  = 0U;
static bool          s_sec_unlocked      = false;
static bool          s_seed_valid        = false;
static uint32_t      s_current_seed      = 0U;
static uint8_t       s_sec_fail_count    = 0U;
static uint32_t      s_sec_lock_until_ms = 0U;
static uint32_t      s_seed_prng         = 0x20261217U;
static uint8_t       s_wakeup_source     = 0U;
static int8_t        s_ambient_dbfs      = -60;
static uint32_t      s_now_ms            = 0U;

static bool isotp_can_tx_adapter(uint32_t std_id, const uint8_t *data, uint8_t dlc)
{
    return drv_can_send(std_id, data, dlc, 20U);
}

static uint32_t uds_next_seed(uint32_t salt)
{
    s_seed_prng ^= salt + 0x9E3779B9U + (s_seed_prng << 6U) + (s_seed_prng >> 2U);
    if (0U == s_seed_prng)
    {
        s_seed_prng = 0x5A5AA5A5U;
    }
    return s_seed_prng;
}

static uint32_t uds_compute_key(uint32_t seed)
{
    return (seed ^ 0xA55A5AA5U) + 0x13572468U;
}

static void uds_send_nrc(uint8_t sid, uint8_t nrc)
{
    uint8_t resp[3] = {UDS_SID_NEG_RESP, sid, nrc};
    (void) isotp_send(&s_isotp, resp, 3U, s_now_ms);
}

static void uds_reset_to_default_session(void)
{
    s_session      = UDS_SESSION_DEFAULT;
    s_sec_unlocked = false;
    s_seed_valid   = false;
}

static void handle_session_ctrl(const uint8_t *pdu, uint16_t len)
{
    if (2U != len)
    {
        uds_send_nrc(UDS_SID_SESSION_CTRL, UDS_NRC_INCORRECT_MSG_LEN);
        return;
    }

    uint8_t sub = (uint8_t) (pdu[1] & 0x7FU);
    bool suppress_pos = (0U != (pdu[1] & 0x80U));

    if (UDS_SESSION_DEFAULT == sub)
    {
        uds_reset_to_default_session();
    }
    else if (UDS_SESSION_EXTENDED == sub)
    {
        s_session          = UDS_SESSION_EXTENDED;
        s_last_activity_ms = s_now_ms;
    }
    else
    {
        uds_send_nrc(UDS_SID_SESSION_CTRL, UDS_NRC_SUBFUNC_NOT_SUPPORTED);
        return;
    }

    if (!suppress_pos)
    {
        /* P2 = 50 ms (0x0032), P2* = 5000 ms (500 * 10ms = 0x01F4) */
        uint8_t resp[6] = {
            (uint8_t) (UDS_SID_SESSION_CTRL + 0x40U),
            sub,
            0x00U, 0x32U,
            0x01U, 0xF4U
        };
        (void) isotp_send(&s_isotp, resp, 6U, s_now_ms);
    }
}

static void handle_read_did(const uint8_t *pdu, uint16_t len)
{
    if (3U != len)
    {
        uds_send_nrc(UDS_SID_READ_DID, UDS_NRC_INCORRECT_MSG_LEN);
        return;
    }

    uint16_t did = (uint16_t) (((uint16_t) pdu[1] << 8U) | pdu[2]);
    uint8_t  resp[48];
    resp[0] = (uint8_t) (UDS_SID_READ_DID + 0x40U);
    resp[1] = pdu[1];
    resp[2] = pdu[2];

    switch (did)
    {
        case 0xF195U:
        {
            const char *ver = UDS_FW_VERSION_STR;
            uint16_t vlen = (uint16_t) strlen(ver);
            memcpy(&resp[3], ver, vlen);
            (void) isotp_send(&s_isotp, resp, (uint16_t) (3U + vlen), s_now_ms);
            break;
        }

        case 0x0100U:
        {
            nvm_data_t nvm;
            drv_nvm_get(&nvm);
            resp[3] = nvm.eq_preset;
            resp[4] = nvm.svc_enable;
            (void) isotp_send(&s_isotp, resp, 5U, s_now_ms);
            break;
        }

        case 0x0101U:
        {
            resp[3] = s_wakeup_source;
            resp[4] = (uint8_t) s_ambient_dbfs;
            (void) isotp_send(&s_isotp, resp, 5U, s_now_ms);
            break;
        }

        case 0x0102U:
        {
            nvm_data_t nvm;
            drv_nvm_get(&nvm);
            uint16_t pos = 3U;
            if (0U != (nvm.dtc_mask & NVM_DTC_BIT_BCM_TIMEOUT))
            {
                resp[pos++] = 0xC1U;
                resp[pos++] = 0x00U;
                resp[pos++] = 0x87U;
            }
            if (0U != (nvm.dtc_mask & NVM_DTC_BIT_CAN_BUS_ERR))
            {
                resp[pos++] = 0xC0U;
                resp[pos++] = 0x73U;
                resp[pos++] = 0x88U;
            }
            (void) isotp_send(&s_isotp, resp, pos, s_now_ms);
            break;
        }

        default:
            uds_send_nrc(UDS_SID_READ_DID, UDS_NRC_REQUEST_OUT_OF_RANGE);
            break;
    }
}

static void handle_write_did(const uint8_t *pdu, uint16_t len)
{
    if (UDS_SESSION_EXTENDED != s_session)
    {
        uds_send_nrc(UDS_SID_WRITE_DID, UDS_NRC_SERVICE_NOT_SUPP_IN_SESSION);
        return;
    }

    if (len < 3U)
    {
        uds_send_nrc(UDS_SID_WRITE_DID, UDS_NRC_INCORRECT_MSG_LEN);
        return;
    }

    if (!s_sec_unlocked)
    {
        uds_send_nrc(UDS_SID_WRITE_DID, UDS_NRC_SECURITY_ACCESS_DENIED);
        return;
    }

    uint16_t did = (uint16_t) (((uint16_t) pdu[1] << 8U) | pdu[2]);
    if (0x0100U != did)
    {
        uds_send_nrc(UDS_SID_WRITE_DID, UDS_NRC_REQUEST_OUT_OF_RANGE);
        return;
    }

    if (5U != len)
    {
        uds_send_nrc(UDS_SID_WRITE_DID, UDS_NRC_INCORRECT_MSG_LEN);
        return;
    }

    uint8_t eq_preset  = pdu[3];
    uint8_t svc_enable = pdu[4];
    if ((eq_preset > 2U) || (svc_enable > 1U))
    {
        uds_send_nrc(UDS_SID_WRITE_DID, UDS_NRC_REQUEST_OUT_OF_RANGE);
        return;
    }

    if (!drv_nvm_set_audio_cfg(eq_preset, svc_enable))
    {
        uds_send_nrc(UDS_SID_WRITE_DID, UDS_NRC_CONDITIONS_NOT_CORRECT);
        return;
    }

    bsp_uart_printf("[%lu ms] UDS 0x2E saved to Data Flash: EQ=%u SVC=%u\r\n",
                    (unsigned long) s_now_ms,
                    (unsigned int) eq_preset,
                    (unsigned int) svc_enable);

    uint8_t resp[3] = {(uint8_t) (UDS_SID_WRITE_DID + 0x40U), pdu[1], pdu[2]};
    (void) isotp_send(&s_isotp, resp, 3U, s_now_ms);
}

static void handle_sec_access(const uint8_t *pdu, uint16_t len)
{
    if (UDS_SESSION_EXTENDED != s_session)
    {
        uds_send_nrc(UDS_SID_SEC_ACCESS, UDS_NRC_SERVICE_NOT_SUPP_IN_SESSION);
        return;
    }

    if (len < 2U)
    {
        uds_send_nrc(UDS_SID_SEC_ACCESS, UDS_NRC_INCORRECT_MSG_LEN);
        return;
    }

    /* 检查错钥延时惩罚是否仍生效 */
    if ((s_sec_fail_count >= UDS_SEC_MAX_ATTEMPTS) && ((int32_t) (s_sec_lock_until_ms - s_now_ms) > 0))
    {
        uds_send_nrc(UDS_SID_SEC_ACCESS, UDS_NRC_REQUIRED_TIME_DELAY_NOT_EXPIRE);
        return;
    }
    if ((s_sec_fail_count >= UDS_SEC_MAX_ATTEMPTS) && ((int32_t) (s_sec_lock_until_ms - s_now_ms) <= 0))
    {
        s_sec_fail_count = 0U;
    }

    uint8_t sub = pdu[1];
    if (0x01U == sub)
    {
        if (2U != len)
        {
            uds_send_nrc(UDS_SID_SEC_ACCESS, UDS_NRC_INCORRECT_MSG_LEN);
            return;
        }

        uint8_t resp[6];
        resp[0] = (uint8_t) (UDS_SID_SEC_ACCESS + 0x40U);
        resp[1] = 0x01U;

        if (s_sec_unlocked)
        {
            /* ISO 14229: 已解锁状态下请求 Seed 返回全 0 */
            memset(&resp[2], 0, 4U);
        }
        else
        {
            s_current_seed = uds_next_seed(s_now_ms);
            s_seed_valid   = true;
            resp[2] = (uint8_t) ((s_current_seed >> 24U) & 0xFFU);
            resp[3] = (uint8_t) ((s_current_seed >> 16U) & 0xFFU);
            resp[4] = (uint8_t) ((s_current_seed >> 8U) & 0xFFU);
            resp[5] = (uint8_t) (s_current_seed & 0xFFU);
        }
        (void) isotp_send(&s_isotp, resp, 6U, s_now_ms);
    }
    else if (0x02U == sub)
    {
        if (6U != len)
        {
            uds_send_nrc(UDS_SID_SEC_ACCESS, UDS_NRC_INCORRECT_MSG_LEN);
            return;
        }
        if (!s_seed_valid)
        {
            uds_send_nrc(UDS_SID_SEC_ACCESS, UDS_NRC_CONDITIONS_NOT_CORRECT);
            return;
        }

        uint32_t rx_key = ((uint32_t) pdu[2] << 24U) |
                          ((uint32_t) pdu[3] << 16U) |
                          ((uint32_t) pdu[4] << 8U)  |
                          (uint32_t) pdu[5];
        uint32_t expected_key = uds_compute_key(s_current_seed);
        s_seed_valid = false;

        if (rx_key == expected_key)
        {
            s_sec_unlocked   = true;
            s_sec_fail_count = 0U;
            uint8_t resp[2]  = {(uint8_t) (UDS_SID_SEC_ACCESS + 0x40U), 0x02U};
            (void) isotp_send(&s_isotp, resp, 2U, s_now_ms);
        }
        else
        {
            s_sec_fail_count++;
            if (s_sec_fail_count >= UDS_SEC_MAX_ATTEMPTS)
            {
                s_sec_lock_until_ms = s_now_ms + UDS_SEC_PENALTY_MS;
                uds_send_nrc(UDS_SID_SEC_ACCESS, UDS_NRC_EXCEED_NUMBER_OF_ATTEMPTS);
            }
            else
            {
                uds_send_nrc(UDS_SID_SEC_ACCESS, UDS_NRC_INVALID_KEY);
            }
        }
    }
    else
    {
        uds_send_nrc(UDS_SID_SEC_ACCESS, UDS_NRC_SUBFUNC_NOT_SUPPORTED);
    }
}

static void handle_tester_present(const uint8_t *pdu, uint16_t len)
{
    if (2U != len)
    {
        uds_send_nrc(UDS_SID_TESTER_PRESENT, UDS_NRC_INCORRECT_MSG_LEN);
        return;
    }

    uint8_t sub = (uint8_t) (pdu[1] & 0x7FU);
    bool suppress_pos = (0U != (pdu[1] & 0x80U));

    if (0x00U != sub)
    {
        uds_send_nrc(UDS_SID_TESTER_PRESENT, UDS_NRC_SUBFUNC_NOT_SUPPORTED);
        return;
    }

    if (!suppress_pos)
    {
        uint8_t resp[2] = {(uint8_t) (UDS_SID_TESTER_PRESENT + 0x40U), 0x00U};
        (void) isotp_send(&s_isotp, resp, 2U, s_now_ms);
    }
}

static void handle_clear_dtc(const uint8_t *pdu, uint16_t len)
{
    if (4U != len)
    {
        uds_send_nrc(UDS_SID_CLEAR_DTC, UDS_NRC_INCORRECT_MSG_LEN);
        return;
    }

    if ((0xFFU == pdu[1]) && (0xFFU == pdu[2]) && (0xFFU == pdu[3]))
    {
        (void) drv_nvm_clear_all_dtc();
        uint8_t resp[1] = {(uint8_t) (UDS_SID_CLEAR_DTC + 0x40U)};
        (void) isotp_send(&s_isotp, resp, 1U, s_now_ms);
    }
    else
    {
        uds_send_nrc(UDS_SID_CLEAR_DTC, UDS_NRC_REQUEST_OUT_OF_RANGE);
    }
}

static void on_isotp_pdu(const uint8_t *pdu, uint16_t len)
{
    if ((NULL == pdu) || (0U == len))
    {
        return;
    }

    /* 收到合法诊断请求刷新 S3 会话保活计时器 */
    if (UDS_SESSION_DEFAULT != s_session)
    {
        s_last_activity_ms = s_now_ms;
    }

    uint8_t sid = pdu[0];
    switch (sid)
    {
        case UDS_SID_SESSION_CTRL:
            handle_session_ctrl(pdu, len);
            break;
        case UDS_SID_READ_DID:
            handle_read_did(pdu, len);
            break;
        case UDS_SID_WRITE_DID:
            handle_write_did(pdu, len);
            break;
        case UDS_SID_SEC_ACCESS:
            handle_sec_access(pdu, len);
            break;
        case UDS_SID_TESTER_PRESENT:
            handle_tester_present(pdu, len);
            break;
        case UDS_SID_CLEAR_DTC:
            handle_clear_dtc(pdu, len);
            break;
        default:
            uds_send_nrc(sid, UDS_NRC_SERVICE_NOT_SUPPORTED);
            break;
    }
}

void uds_server_init(void)
{
    uds_reset_to_default_session();
    s_sec_fail_count    = 0U;
    s_sec_lock_until_ms = 0U;
    isotp_init(&s_isotp, UDS_CAN_RX_ID, UDS_CAN_TX_ID, isotp_can_tx_adapter, on_isotp_pdu);
}

bool uds_server_on_can_rx(uint32_t id, const uint8_t *data, uint8_t dlc, uint32_t now_ms)
{
    s_now_ms = now_ms;
    return isotp_on_can_rx(&s_isotp, id, data, dlc, now_ms);
}

void uds_server_poll(uint32_t now_ms)
{
    s_now_ms = now_ms;
    isotp_poll(&s_isotp, now_ms);

    if ((UDS_SESSION_DEFAULT != s_session) && ((now_ms - s_last_activity_ms) >= UDS_S3_TIMEOUT_MS))
    {
        uds_reset_to_default_session();
        bsp_uart_printf("[%lu ms] UDS S3 timeout -> fallback to Default Session (locked)\r\n",
                        (unsigned long) now_ms);
    }
}

void uds_server_set_runtime_info(uint8_t wakeup_source, int8_t ambient_noise_dbfs)
{
    s_wakeup_source = wakeup_source;
    s_ambient_dbfs  = ambient_noise_dbfs;
}

bool uds_server_is_extended_session(void)
{
    return (UDS_SESSION_EXTENDED == s_session);
}
