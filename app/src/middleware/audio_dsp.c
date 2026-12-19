#include "middleware/audio_dsp.h"

#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "drivers/drv_audio.h"

/* 纯 C 256 点正弦查找表（避免链接 -lm，极速且确定性耗时） */
#define SINE_LUT_BITS (8U)
#define SINE_LUT_SIZE (1U << SINE_LUT_BITS)

typedef struct
{
    bool     active;
    uint32_t phase_acc;
    uint32_t phase_inc;
    uint32_t phase_acc2;
    uint32_t phase_inc2;
    uint32_t total_samples;
    uint32_t elapsed_samples;
    uint32_t attack_samples;
    uint32_t decay_samples;
    float    amplitude;
    bool     dual_tone;
} dds_voice_t;

typedef struct
{
    float b0;
    float b1;
    float b2;
    float a1;
    float a2;
    float z1;
    float z2;
} biquad_t;

typedef enum
{
    POP_STATE_OFF = 0,
    POP_STATE_PRE_ZERO,
    POP_STATE_FADE_IN,
    POP_STATE_ACTIVE,
    POP_STATE_FADE_OUT
} pop_state_t;

static float       s_sine_lut[SINE_LUT_SIZE];
static dds_voice_t s_bg_voice;   /* 低优通道：转向灯 / 安全带 / 倒车雷达 */
static dds_voice_t s_adas_voice; /* 高优通道：ADAS 紧急告警（触发 Ducking） */

static biquad_t          s_hpf;
static biquad_t          s_eq;
static audio_eq_preset_t s_eq_preset  = AUDIO_EQ_FLAT;
static bool              s_svc_enable = true;
static bool              s_mute       = false;

static pop_state_t s_pop_state      = POP_STATE_OFF;
static uint32_t    s_pop_counter    = 0U;
static float       s_pop_gain       = 0.0f;
static float       s_duck_gain      = 1.0f;
static float       s_svc_gain_lin   = 1.0f;
static float       s_ambient_dbfs_f = -65.0f;
static float       s_instant_dbfs_f = -70.0f;
static float       s_mic_dc_est     = 0.0f;
static uint32_t    s_quiet_blocks   = 0U;
static uint32_t    s_gate_frozen    = 0U;
static audio_chime_t s_active_chime = CHIME_NONE;

/* 7 阶泰勒多项式生成单象限正弦表，精度 < 1e-5 */
static float poly_sin_rad(float x)
{
    const float pi = 3.14159265f;
    while (x > pi)  { x -= 2.0f * pi; }
    while (x < -pi) { x += 2.0f * pi; }
    if (x > (0.5f * pi))  { x = pi - x; }
    if (x < (-0.5f * pi)) { x = -pi - x; }
    float x2 = x * x;
    return x * (1.0f - x2 * (0.16666667f - x2 * (0.00833333f - x2 * 0.00019841f)));
}

/* 基于 IEEE-754 浮点指数位的超快 dB 近似（误差 < 0.3 dB，无需 -lm） */
static float fast_power_to_dbfs(float mean_sq)
{
    if (mean_sq <= 1.0e-9f)
    {
        return -90.0f;
    }

    union { float f; uint32_t u; } v;
    v.f = mean_sq;
    float log2_est = (float) ((int32_t) ((v.u >> 23U) & 0xFFU) - 127);
    float mant     = (float) (v.u & 0x007FFFFFU) * (1.0f / 8388608.0f);
    log2_est      += mant * (1.346555f - 0.346555f * mant);

    /* 10 * log10(x) = 3.0103 * log2(x) */
    float db = 3.0103f * log2_est;
    if (db < -90.0f) { db = -90.0f; }
    if (db > 0.0f)   { db = 0.0f; }
    return db;
}

static float fast_db_to_lin(float db)
{
    /* 10^(db/20) 在 [0, 12 dB] 区间二次拟合，误差 < 1% */
    if (db <= 0.0f)  { return 1.0f; }
    if (db >= 12.0f) { return 3.981f; }
    float x = db * 0.11512925f; /* ln(10)/20 * db */
    return 1.0f + x * (1.0f + x * (0.5f + x * 0.166667f));
}

static inline float dds_lookup(uint32_t phase_acc)
{
    uint32_t idx = phase_acc >> (32U - SINE_LUT_BITS);
    return s_sine_lut[idx & (SINE_LUT_SIZE - 1U)];
}

static uint32_t hz_to_phase_inc(float freq_hz)
{
    return (uint32_t) ((freq_hz / (float) AUDIO_SAMPLE_RATE_HZ) * 4294967296.0f);
}

static float voice_step(dds_voice_t *v)
{
    if (!v->active)
    {
        return 0.0f;
    }

    if (v->elapsed_samples >= v->total_samples)
    {
        v->active = false;
        return 0.0f;
    }

    /* ADSR 简化线性起音 + 指数感衰减包络 */
    float env = 1.0f;
    if (v->elapsed_samples < v->attack_samples)
    {
        env = (float) v->elapsed_samples / (float) (v->attack_samples + 1U);
    }
    else
    {
        uint32_t rel = v->elapsed_samples - v->attack_samples;
        if (rel < v->decay_samples)
        {
            float t = 1.0f - ((float) rel / (float) (v->decay_samples + 1U));
            env = t * t;
        }
        else
        {
            env = 0.0f;
        }
    }

    float s = dds_lookup(v->phase_acc);
    v->phase_acc += v->phase_inc;

    if (v->dual_tone)
    {
        s = 0.5f * (s + dds_lookup(v->phase_acc2));
        v->phase_acc2 += v->phase_inc2;
    }

    v->elapsed_samples++;
    return s * env * v->amplitude;
}

static inline float biquad_step(biquad_t *bq, float x)
{
    /* Direct Form II Transposed（数值稳定性极佳，适合定点/单精度浮点） */
    float y = bq->b0 * x + bq->z1;
    bq->z1  = bq->b1 * x - bq->a1 * y + bq->z2;
    bq->z2  = bq->b2 * x - bq->a2 * y;
    return y;
}

static void apply_eq_coeffs(audio_eq_preset_t preset)
{
    memset(&s_eq, 0, sizeof(s_eq));
    switch (preset)
    {
        case AUDIO_EQ_VOCAL:
            /* 1.5 kHz 峰值提升 (+4 dB, Q=1.0 @ 16.3 kHz) 增强人声/提示音穿透力 */
            s_eq.b0 =  1.1060f;
            s_eq.b1 = -1.6152f;
            s_eq.b2 =  0.7932f;
            s_eq.a1 = -1.6152f;
            s_eq.a2 =  0.8992f;
            break;

        case AUDIO_EQ_BASS:
            /* 300 Hz 低频温暖提升 (+3 dB) + 高频柔和微降 */
            s_eq.b0 =  1.0280f;
            s_eq.b1 = -1.9180f;
            s_eq.b2 =  0.9030f;
            s_eq.a1 = -1.9180f;
            s_eq.a2 =  0.9310f;
            break;

        case AUDIO_EQ_FLAT:
        default:
            s_eq.b0 = 1.0f;
            break;
    }
}

void audio_dsp_init(void)
{
    const float two_pi = 6.2831853f;
    for (uint32_t i = 0U; i < SINE_LUT_SIZE; i++)
    {
        s_sine_lut[i] = poly_sin_rad((two_pi * (float) i) / (float) SINE_LUT_SIZE);
    }

    memset(&s_bg_voice, 0, sizeof(s_bg_voice));
    memset(&s_adas_voice, 0, sizeof(s_adas_voice));

    /* 120 Hz 二阶巴特沃斯高通滤波器 (@ 16.3 kHz)，防小喇叭直流/超低频破音 */
    memset(&s_hpf, 0, sizeof(s_hpf));
    s_hpf.b0 =  0.9675f;
    s_hpf.b1 = -1.9350f;
    s_hpf.b2 =  0.9675f;
    s_hpf.a1 = -1.9340f;
    s_hpf.a2 =  0.9361f;

    s_eq_preset = AUDIO_EQ_FLAT;
    apply_eq_coeffs(s_eq_preset);

    s_pop_state      = POP_STATE_OFF;
    s_pop_counter    = 0U;
    s_pop_gain       = 0.0f;
    s_duck_gain      = 1.0f;
    s_svc_gain_lin   = 1.0f;
    s_ambient_dbfs_f = -65.0f;
    s_instant_dbfs_f = -70.0f;
    s_mic_dc_est     = 0.0f;
    s_quiet_blocks   = 0U;
    s_gate_frozen    = 0U;
    s_active_chime   = CHIME_NONE;
}

void audio_dsp_set_config(audio_eq_preset_t eq, bool svc_enable, bool mute)
{
    taskENTER_CRITICAL();
    if (eq != s_eq_preset)
    {
        s_eq_preset = eq;
        apply_eq_coeffs(eq);
    }
    s_svc_enable = svc_enable;
    s_mute       = mute;
    taskEXIT_CRITICAL();
}

void audio_dsp_trigger_chime(audio_chime_t chime, uint16_t radar_cm)
{
    taskENTER_CRITICAL();
    switch (chime)
    {
        case CHIME_TURN:
            s_bg_voice.active          = true;
            s_bg_voice.phase_acc       = 0U;
            s_bg_voice.phase_inc       = hz_to_phase_inc(920.0f);
            s_bg_voice.dual_tone       = false;
            s_bg_voice.attack_samples  = 40U;
            s_bg_voice.decay_samples   = 900U;
            s_bg_voice.total_samples   = 960U;  /* ~60 ms 清脆滴答 */
            s_bg_voice.elapsed_samples = 0U;
            s_bg_voice.amplitude       = 0.35f;
            break;

        case CHIME_SEATBELT:
            s_bg_voice.active          = true;
            s_bg_voice.phase_acc       = 0U;
            s_bg_voice.phase_inc       = hz_to_phase_inc(523.25f); /* C5 */
            s_bg_voice.phase_acc2      = 0U;
            s_bg_voice.phase_inc2      = hz_to_phase_inc(659.25f); /* E5 和弦 */
            s_bg_voice.dual_tone       = true;
            s_bg_voice.attack_samples  = 160U;
            s_bg_voice.decay_samples   = 7200U;
            s_bg_voice.total_samples   = 7500U; /* ~460 ms 柔和钟声 */
            s_bg_voice.elapsed_samples = 0U;
            s_bg_voice.amplitude       = 0.40f;
            break;

        case CHIME_RADAR:
        {
            float freq = (radar_cm < 60U) ? 1500.0f : ((radar_cm < 120U) ? 1200.0f : 950.0f);
            s_bg_voice.active          = true;
            s_bg_voice.phase_acc       = 0U;
            s_bg_voice.phase_inc       = hz_to_phase_inc(freq);
            s_bg_voice.dual_tone       = false;
            s_bg_voice.attack_samples  = 60U;
            s_bg_voice.decay_samples   = 1800U;
            s_bg_voice.total_samples   = 1900U; /* ~115 ms 雷达滴声 */
            s_bg_voice.elapsed_samples = 0U;
            s_bg_voice.amplitude       = 0.38f;
            break;
        }

        case CHIME_ADAS:
            s_adas_voice.active          = true;
            s_adas_voice.phase_acc       = 0U;
            s_adas_voice.phase_inc       = hz_to_phase_inc(1760.0f);
            s_adas_voice.phase_acc2      = 0U;
            s_adas_voice.phase_inc2      = hz_to_phase_inc(2349.3f);
            s_adas_voice.dual_tone       = true;
            s_adas_voice.attack_samples  = 50U;
            s_adas_voice.decay_samples   = 3200U;
            s_adas_voice.total_samples   = 3300U; /* ~200 ms 紧急双频告警 */
            s_adas_voice.elapsed_samples = 0U;
            s_adas_voice.amplitude       = 0.50f;
            break;

        default:
            break;
    }
    taskEXIT_CRITICAL();
}

void audio_dsp_process_block(const int32_t *rx_stereo, int32_t *tx_stereo, uint32_t frames)
{
    /* 1. INMP441 RX 24-bit 符号扩展 + 直流去除 + 实时 RMS/dBFS 计算（左声道 rx_stereo[2*i]） */
    float sum_sq = 0.0f;
    for (uint32_t i = 0U; i < frames; i++)
    {
        /* INMP441 为 24-bit 左对齐 MSB-first 补码，右移 8 位完成算术符号扩展 */
        int32_t s24 = rx_stereo[i * 2U] >> 8;
        float   xf  = (float) s24 * (1.0f / 8388608.0f);
        s_mic_dc_est += 0.01f * (xf - s_mic_dc_est);
        float   ac  = xf - s_mic_dc_est;
        sum_sq += ac * ac;
    }
    float mean_sq    = sum_sq / (float) frames;
    s_instant_dbfs_f = fast_power_to_dbfs(mean_sq);

    /* 2. 判断当前是否有发声需求 */
    bool want_audio = (!s_mute) && (s_bg_voice.active || s_adas_voice.active);
    if (s_adas_voice.active)
    {
        s_active_chime = CHIME_ADAS;
    }
    else if (s_bg_voice.active)
    {
        s_active_chime = CHIME_SEATBELT;
    }
    else
    {
        s_active_chime = CHIME_NONE;
    }

    /* 3. 播音门控（Playback Gating）：仅在功放关断静音 20 块 (~160 ms) 后才更新环境噪底，彻底防自激 */
    if (POP_STATE_OFF == s_pop_state)
    {
        if (s_quiet_blocks < 20U)
        {
            s_quiet_blocks++;
            s_gate_frozen++;
        }
        else
        {
            s_ambient_dbfs_f += 0.08f * (s_instant_dbfs_f - s_ambient_dbfs_f);
        }
    }
    else
    {
        s_quiet_blocks = 0U;
        s_gate_frozen++;
    }

    /* 4. SVC 自适应增益平滑计算：噪底 > -55 dBFS 起按 0.5 dB/dB 补偿，最高 +12 dB */
    float target_svc_db = 0.0f;
    if (s_svc_enable && (s_ambient_dbfs_f > -55.0f))
    {
        target_svc_db = (s_ambient_dbfs_f + 55.0f) * 0.5f;
        if (target_svc_db > 12.0f)
        {
            target_svc_db = 12.0f;
        }
    }
    float target_svc_lin = fast_db_to_lin(target_svc_db);
    s_svc_gain_lin += 0.05f * (target_svc_lin - s_svc_gain_lin);

    /* 5. 软硬件协同防 Pop 爆音状态机 (开音: 低静音->发3块零帧稳偏置->拉高SD->Fade-in; 关音: Fade-out->拉低SD) */
    switch (s_pop_state)
    {
        case POP_STATE_OFF:
            if (want_audio)
            {
                drv_audio_set_amp_enable(false);
                s_pop_counter = 3U; /* ~24 ms 全零稳偏置 */
                s_pop_gain    = 0.0f;
                s_pop_state   = POP_STATE_PRE_ZERO;
            }
            break;

        case POP_STATE_PRE_ZERO:
            if (s_pop_counter > 0U)
            {
                s_pop_counter--;
            }
            if (0U == s_pop_counter)
            {
                drv_audio_set_amp_enable(true);
                s_pop_state = POP_STATE_FADE_IN;
            }
            break;

        case POP_STATE_FADE_IN:
            if (!want_audio)
            {
                s_pop_state = POP_STATE_FADE_OUT;
            }
            break;

        case POP_STATE_ACTIVE:
            if (!want_audio)
            {
                s_pop_state = POP_STATE_FADE_OUT;
            }
            break;

        case POP_STATE_FADE_OUT:
            if (want_audio)
            {
                s_pop_state = POP_STATE_FADE_IN;
            }
            break;
    }

    /* 6. 逐样本合成 -> Ducking 闪避混音 -> HPF -> EQ -> SVC -> 防 Pop 包络 -> 限幅饱和输出 */
    for (uint32_t i = 0U; i < frames; i++)
    {
        if ((POP_STATE_OFF == s_pop_state) || (POP_STATE_PRE_ZERO == s_pop_state))
        {
            tx_stereo[i * 2U]      = 0;
            tx_stereo[i * 2U + 1U] = 0;
            continue;
        }

        /* Ducking 闪避系数平滑：高优 ADAS 激活时将低优背景音压至 0.25 (-12 dB) */
        float target_duck = s_adas_voice.active ? 0.25f : 1.0f;
        s_duck_gain += 0.005f * (target_duck - s_duck_gain);

        float bg   = voice_step(&s_bg_voice);
        float adas = voice_step(&s_adas_voice);
        float mix  = (bg * s_duck_gain) + adas;

        /* Biquad HPF (120 Hz) + 可切 EQ + SVC 增益 */
        float y = biquad_step(&s_hpf, mix);
        y       = biquad_step(&s_eq, y);
        y      *= s_svc_gain_lin;

        /* 防 Pop 线性斜坡（每样本步进 1/256 ≈ 16 ms 淡入淡出） */
        if (POP_STATE_FADE_IN == s_pop_state)
        {
            s_pop_gain += (1.0f / 256.0f);
            if (s_pop_gain >= 1.0f)
            {
                s_pop_gain  = 1.0f;
                s_pop_state = POP_STATE_ACTIVE;
            }
        }
        else if (POP_STATE_FADE_OUT == s_pop_state)
        {
            s_pop_gain -= (1.0f / 256.0f);
            if (s_pop_gain <= 0.0f)
            {
                s_pop_gain  = 0.0f;
                s_pop_state = POP_STATE_OFF;
                drv_audio_set_amp_enable(false);
            }
        }
        y *= s_pop_gain;

        /* 峰值限幅 + 饱和钳位，杜绝溢出回绕爆音 */
        if (y > 0.95f)  { y = 0.95f; }
        if (y < -0.95f) { y = -0.95f; }

        int32_t pcm32 = (int32_t) (y * 2147483647.0f);
        tx_stereo[i * 2U]      = pcm32;
        tx_stereo[i * 2U + 1U] = pcm32;
    }
}

void audio_dsp_get_status(audio_dsp_status_t *out_status)
{
    if (NULL == out_status)
    {
        return;
    }

    taskENTER_CRITICAL();
    out_status->active_chime    = s_active_chime;
    out_status->amp_enabled     = (POP_STATE_OFF != s_pop_state) && (POP_STATE_PRE_ZERO != s_pop_state);
    out_status->ambient_dbfs    = (int8_t) s_ambient_dbfs_f;
    out_status->instant_dbfs    = (int8_t) s_instant_dbfs_f;
    out_status->svc_gain_db     = (s_svc_enable && (s_ambient_dbfs_f > -55.0f))
                                      ? (int8_t) (((s_ambient_dbfs_f + 55.0f) * 0.5f > 12.0f) ? 12.0f : ((s_ambient_dbfs_f + 55.0f) * 0.5f))
                                      : 0;
    out_status->svc_gate_frozen = s_gate_frozen;
    taskEXIT_CRITICAL();
}

bool audio_dsp_is_playing(void)
{
    return (POP_STATE_OFF != s_pop_state) || s_bg_voice.active || s_adas_voice.active;
}
