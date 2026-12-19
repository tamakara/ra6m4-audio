#ifndef DRV_AUDIO_H_
#define DRV_AUDIO_H_

#include <stdbool.h>
#include <stdint.h>

#define AUDIO_SAMPLE_RATE_HZ (16304U) /* GPT1 2.087 MHz / 2 / 64 BCLK */
#define AUDIO_FRAME_SAMPLES  (128U)   /* 每块 128 个立体声采样帧 (~7.85 ms) */
#define AUDIO_SLOT_WORDS     (AUDIO_FRAME_SAMPLES * 2U) /* 左右声道各 1 个 32-bit word */
#define AUDIO_BLOCK_BYTES    (AUDIO_SLOT_WORDS * sizeof(int32_t))

typedef struct
{
    uint32_t dma_blocks;
    uint32_t last_dsp_us;
    uint32_t max_dsp_us;
    uint32_t avg_dsp_us;
    uint32_t i2s_err_count;
    uint32_t last_err_code;
} drv_audio_perf_t;

/**
 * @brief 帧处理回调：输入麦克风 RX 32-bit 立体声缓冲，填充功放 TX 32-bit 立体声缓冲
 */
typedef void (*drv_audio_process_cb_t)(const int32_t *rx_stereo, int32_t *tx_stereo, uint32_t frames);

/**
 * @brief 初始化内部音频时钟 GPT1 (GTIOC1A) 与全双工 SSIE0，保持功放静音防爆音
 */
bool drv_audio_init(drv_audio_process_cb_t process_cb);

/**
 * @brief 启动全双工音频任务（DMA 双缓冲乒乓流 + DWT 耗时统计）
 */
bool drv_audio_start(void);

/**
 * @brief 控制 MAX98357A 硬件静音脚 AMP_SD_MODE (P104)：true 开启功放，false 硬件关断静音
 */
void drv_audio_set_amp_enable(bool enable);

/**
 * @brief 休眠前安全关停功放与 SSIE0/GPT1，唤醒后恢复
 */
void drv_audio_suspend(void);
void drv_audio_resume(void);

/**
 * @brief 获取 DWT 实测的 DSP 每帧耗时与运行统计
 */
void drv_audio_get_perf(drv_audio_perf_t *out_perf);

#endif /* DRV_AUDIO_H_ */
