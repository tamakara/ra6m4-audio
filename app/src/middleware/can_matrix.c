#include "middleware/can_matrix.h"

#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

static can_vehicle_state_t s_state;

uint32_t can_sig_extract_intel(const uint8_t *data, uint8_t start_bit, uint8_t length)
{
    uint32_t val = 0U;

    for (uint8_t i = 0U; i < length; i++)
    {
        uint8_t bit_pos     = (uint8_t) (start_bit + i);
        uint8_t byte_idx    = (uint8_t) (bit_pos / 8U);
        uint8_t bit_in_byte = (uint8_t) (bit_pos % 8U);
        uint32_t bit        = (uint32_t) ((data[byte_idx] >> bit_in_byte) & 0x01U);
        val |= (bit << i);
    }

    return val;
}

void can_sig_pack_intel(uint8_t *data, uint8_t start_bit, uint8_t length, uint32_t value)
{
    for (uint8_t i = 0U; i < length; i++)
    {
        uint8_t bit_pos     = (uint8_t) (start_bit + i);
        uint8_t byte_idx    = (uint8_t) (bit_pos / 8U);
        uint8_t bit_in_byte = (uint8_t) (bit_pos % 8U);

        if (0U != ((value >> i) & 0x01U))
        {
            data[byte_idx] = (uint8_t) (data[byte_idx] | (uint8_t) (1U << bit_in_byte));
        }
        else
        {
            data[byte_idx] = (uint8_t) (data[byte_idx] & (uint8_t) (~(1U << bit_in_byte)));
        }
    }
}

uint32_t can_sig_extract_motorola(const uint8_t *data, uint8_t start_bit_msb, uint8_t length)
{
    uint32_t val        = 0U;
    uint8_t byte_idx    = (uint8_t) (start_bit_msb / 8U);
    uint8_t bit_in_byte = (uint8_t) (start_bit_msb % 8U);

    for (uint8_t i = 0U; i < length; i++)
    {
        uint32_t bit = (uint32_t) ((data[byte_idx] >> bit_in_byte) & 0x01U);
        val = (val << 1U) | bit;

        if (0U == bit_in_byte)
        {
            byte_idx++;
            bit_in_byte = 7U;
        }
        else
        {
            bit_in_byte--;
        }
    }

    return val;
}

void can_sig_pack_motorola(uint8_t *data, uint8_t start_bit_msb, uint8_t length, uint32_t value)
{
    uint8_t byte_idx    = (uint8_t) (start_bit_msb / 8U);
    uint8_t bit_in_byte = (uint8_t) (start_bit_msb % 8U);

    for (uint8_t i = 0U; i < length; i++)
    {
        uint8_t shift = (uint8_t) (length - 1U - i);
        if (0U != ((value >> shift) & 0x01U))
        {
            data[byte_idx] = (uint8_t) (data[byte_idx] | (uint8_t) (1U << bit_in_byte));
        }
        else
        {
            data[byte_idx] = (uint8_t) (data[byte_idx] & (uint8_t) (~(1U << bit_in_byte)));
        }

        if (0U == bit_in_byte)
        {
            byte_idx++;
            bit_in_byte = 7U;
        }
        else
        {
            bit_in_byte--;
        }
    }
}

void can_matrix_init(void)
{
    memset(&s_state, 0, sizeof(s_state));
    s_state.radar_dist_cm = 400U;
}

bool can_matrix_process_rx(uint32_t id, const uint8_t *data, uint8_t dlc, uint32_t now_ms)
{
    if ((NULL == data) || (dlc < 8U))
    {
        return false;
    }

    if (CAN_ID_BCM_VEHICLE_STATE == id)
    {
        uint16_t speed    = (uint16_t) can_sig_extract_motorola(data, 7U, 12U);
        uint8_t  turn     = (uint8_t)  can_sig_extract_intel(data, 8U, 2U);
        bool     seatbelt = (0U != can_sig_extract_intel(data, 10U, 1U));
        uint8_t  gear     = (uint8_t)  can_sig_extract_intel(data, 16U, 3U);
        uint8_t  cnt      = (uint8_t)  can_sig_extract_intel(data, 56U, 4U);

        taskENTER_CRITICAL();
        if (s_state.bcm_ever_rx)
        {
            uint8_t expected = (uint8_t) ((s_state.bcm_alive_cnt + 1U) & 0x0FU);
            if (cnt != expected)
            {
                s_state.bcm_cnt_err++;
            }
        }
        s_state.speed_0p1_kmh      = speed;
        s_state.turn_signal        = turn;
        s_state.seatbelt_unbuckled = seatbelt;
        s_state.gear_pos           = gear;
        s_state.bcm_alive_cnt      = cnt;
        s_state.bcm_last_rx_ms     = now_ms;
        s_state.bcm_ever_rx        = true;
        s_state.bcm_timeout        = false;
        taskEXIT_CRITICAL();
        return true;
    }

    if (CAN_ID_ADAS_ALERT_CMD == id)
    {
        uint16_t radar = (uint16_t) can_sig_extract_intel(data, 0U, 12U);
        uint8_t  alert = (uint8_t)  can_sig_extract_intel(data, 12U, 3U);
        bool     mute  = (0U != can_sig_extract_intel(data, 15U, 1U));
        uint8_t  eq    = (uint8_t)  can_sig_extract_intel(data, 16U, 3U);
        uint8_t  cnt   = (uint8_t)  can_sig_extract_intel(data, 56U, 4U);

        taskENTER_CRITICAL();
        if (s_state.adas_ever_rx)
        {
            uint8_t expected = (uint8_t) ((s_state.adas_alive_cnt + 1U) & 0x0FU);
            if (cnt != expected)
            {
                s_state.adas_cnt_err++;
            }
        }
        s_state.radar_dist_cm    = radar;
        s_state.adas_alert_level = alert;
        s_state.chime_mute_req   = mute;
        s_state.eq_preset_req    = eq;
        s_state.adas_alive_cnt   = cnt;
        s_state.adas_last_rx_ms  = now_ms;
        s_state.adas_ever_rx     = true;
        taskEXIT_CRITICAL();
        return true;
    }

    return false;
}

bool can_matrix_check_timeout(uint32_t now_ms, bool *out_is_timeout)
{
    bool changed = false;
    bool cur_timeout = false;

    taskENTER_CRITICAL();
    if (s_state.bcm_ever_rx)
    {
        uint32_t elapsed = now_ms - s_state.bcm_last_rx_ms;
        cur_timeout = (elapsed >= CAN_BCM_TIMEOUT_MS);
        if (cur_timeout != s_state.bcm_timeout)
        {
            s_state.bcm_timeout = cur_timeout;
            changed = true;
        }
    }
    taskEXIT_CRITICAL();

    if (NULL != out_is_timeout)
    {
        *out_is_timeout = cur_timeout;
    }

    return changed;
}

void can_matrix_pack_status(const can_audio_status_t *status, uint8_t out_data[8])
{
    memset(out_data, 0, 8U);
    if (NULL == status)
    {
        return;
    }

    int16_t gain_raw  = (int16_t) status->current_gain_db + 40;
    int16_t noise_raw = (int16_t) status->ambient_noise_dbfs + 90;
    if (gain_raw < 0)    { gain_raw = 0; }
    if (gain_raw > 60)   { gain_raw = 60; }
    if (noise_raw < 0)   { noise_raw = 0; }
    if (noise_raw > 90)  { noise_raw = 90; }

    can_sig_pack_intel(out_data, 0U,  4U, (uint32_t) (status->active_chime_type & 0x0FU));
    can_sig_pack_intel(out_data, 4U,  3U, (uint32_t) ((uint8_t) status->node_state & 0x07U));
    can_sig_pack_intel(out_data, 7U,  1U, status->bcm_timeout_flag ? 1U : 0U);
    can_sig_pack_intel(out_data, 8U,  8U, (uint32_t) gain_raw);
    can_sig_pack_intel(out_data, 16U, 8U, (uint32_t) noise_raw);
    can_sig_pack_intel(out_data, 24U, 8U, (uint32_t) status->rx_error_count);
    can_sig_pack_intel(out_data, 56U, 4U, (uint32_t) (status->alive_counter & 0x0FU));
}

void can_matrix_get_state(can_vehicle_state_t *out_state)
{
    if (NULL == out_state)
    {
        return;
    }

    taskENTER_CRITICAL();
    *out_state = s_state;
    taskEXIT_CRITICAL();
}
