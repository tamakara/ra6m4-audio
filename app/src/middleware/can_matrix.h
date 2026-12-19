#ifndef CAN_MATRIX_H_
#define CAN_MATRIX_H_

#include <stdbool.h>
#include <stdint.h>

/* 标准 11-bit CAN 帧 ID 定义（与 dbc/cockpit_audio.dbc 严格一致） */
#define CAN_ID_BCM_VEHICLE_STATE (0x100U)
#define CAN_ID_ADAS_ALERT_CMD    (0x110U)
#define CAN_ID_AUDIO_NODE_STATUS (0x200U)

#define CAN_BCM_TIMEOUT_MS       (500U)

typedef enum
{
    CAN_NODE_STATE_INIT        = 0,
    CAN_NODE_STATE_NORMAL      = 1,
    CAN_NODE_STATE_BCM_TIMEOUT = 2,
    CAN_NODE_STATE_SLEEP_PREP  = 3
} can_node_state_t;

typedef struct
{
    /* 来自 0x100 BCM_VehicleState */
    uint16_t speed_0p1_kmh;      /* 原始 12-bit 值，单位 0.1 km/h（如 655 = 65.5 km/h） */
    uint8_t  turn_signal;        /* 0:OFF 1:LEFT 2:RIGHT 3:HAZARD */
    bool     seatbelt_unbuckled; /* true: 未系安全带 */
    uint8_t  gear_pos;           /* 0:P 1:R 2:N 3:D */
    uint8_t  bcm_alive_cnt;
    uint32_t bcm_last_rx_ms;
    bool     bcm_ever_rx;
    bool     bcm_timeout;
    uint32_t bcm_cnt_err;

    /* 来自 0x110 ADAS_AlertCmd */
    uint16_t radar_dist_cm;      /* 12-bit，单位 cm */
    uint8_t  adas_alert_level;   /* 0:NONE 1:INFO 2:WARN 3:URGENT */
    bool     chime_mute_req;
    uint8_t  eq_preset_req;      /* 0:FLAT 1:VOCAL 2:BASS */
    uint8_t  adas_alive_cnt;
    uint32_t adas_last_rx_ms;
    bool     adas_ever_rx;
    uint32_t adas_cnt_err;
} can_vehicle_state_t;

typedef struct
{
    uint8_t          active_chime_type;
    can_node_state_t node_state;
    bool             bcm_timeout_flag;
    int8_t           current_gain_db;     /* -40 .. +20 dB */
    int8_t           ambient_noise_dbfs;  /* -90 .. 0 dBFS */
    uint8_t          rx_error_count;
    uint8_t          alive_counter;       /* 0 .. 15 */
} can_audio_status_t;

/* 通用 DBC 位级编解码接口（Intel 小端 @1+ 与 Motorola 大端 @0+） */
uint32_t can_sig_extract_intel(const uint8_t *data, uint8_t start_bit, uint8_t length);
void     can_sig_pack_intel(uint8_t *data, uint8_t start_bit, uint8_t length, uint32_t value);
uint32_t can_sig_extract_motorola(const uint8_t *data, uint8_t start_bit_msb, uint8_t length);
void     can_sig_pack_motorola(uint8_t *data, uint8_t start_bit_msb, uint8_t length, uint32_t value);

void can_matrix_init(void);

/**
 * @brief 解析收到的 CAN 矩阵报文（0x100 / 0x110）
 * @return true 表示命中已定义矩阵帧并已更新状态，false 表示非矩阵帧（如 UDS 帧）
 */
bool can_matrix_process_rx(uint32_t id, const uint8_t *data, uint8_t dlc, uint32_t now_ms);

/**
 * @brief 周期检查 BCM 0x100 断包超时（500 ms），返回超时状态是否发生跳变
 */
bool can_matrix_check_timeout(uint32_t now_ms, bool *out_is_timeout);

/**
 * @brief 打包 0x200 AUDIO_NodeStatus 报文（8 字节）
 */
void can_matrix_pack_status(const can_audio_status_t *status, uint8_t out_data[8]);

/**
 * @brief 获取当前车辆状态快照
 */
void can_matrix_get_state(can_vehicle_state_t *out_state);

#endif /* CAN_MATRIX_H_ */
