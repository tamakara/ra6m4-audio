#ifndef AUDIO_DSP_H_
#define AUDIO_DSP_H_

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    CHIME_NONE     = 0U,
    CHIME_TURN     = 1U, /* 转向灯清脆滴答 */
    CHIME_SEATBELT = 2U, /* 安全带双音和弦钟声 */
    CHIME_RADAR    = 3U, /* 倒车雷达变频提示音 */
    CHIME_ADAS     = 4U  /* ADAS 最高优先级紧急双频告警（触发 Ducking 闪避） */
} audio_chime_t;

typedef enum
{
    AUDIO_EQ_FLAT  = 0U,
    AUDIO_EQ_VOCAL = 1U,
    AUDIO_EQ_BASS  = 2U
} audio_eq_preset_t;

typedef struct
{
    audio_chime_t active_chime;
    bool          amp_enabled;
    int8_t        ambient_dbfs;    /* 门控估算的环境噪底 (-90 .. 0 dBFS) */
    int8_t        instant_dbfs;    /* 当前麦克风瞬时分贝 (-90 .. 0 dBFS) */
    int8_t        svc_gain_db;     /* SVC 当前自适应补偿增益 (0 .. +12 dB) */
    uint32_t      svc_gate_frozen; /* 播音门控冻结噪底更新计数（防自激佐证） */
} audio_dsp_status_t;

void audio_dsp_init(void);

/**
 * @brief 触发指定类型车载提示音（支持多通道混音与 ADAS Ducking 闪避）
 * @param radar_cm  当触发 CHIME_RADAR 时传入雷达距离以调节提示频率（其他类型传 0）
 */
void audio_dsp_trigger_chime(audio_chime_t chime, uint16_t radar_cm);

/**
 * @brief 在线切换 EQ 预设与 SVC 开关（联动 UDS 0x2E / Data Flash / CAN）
 */
void audio_dsp_set_config(audio_eq_preset_t eq, bool svc_enable, bool mute);

/**
 * @brief 全双工 DMA 帧处理回调（可直接注册给 drv_audio_init）
 */
void audio_dsp_process_block(const int32_t *rx_stereo, int32_t *tx_stereo, uint32_t frames);

/**
 * @brief 查询音频引擎当前状态（是否播音、噪底 dBFS、SVC 增益）
 */
void audio_dsp_get_status(audio_dsp_status_t *out_status);
bool audio_dsp_is_playing(void);

#endif /* AUDIO_DSP_H_ */
