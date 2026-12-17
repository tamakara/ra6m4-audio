#ifndef DRV_NVM_H_
#define DRV_NVM_H_

#include <stdbool.h>
#include <stdint.h>

/* 故障码位图定义（对应 UDS 3 字节标准 DTC） */
#define NVM_DTC_BIT_BCM_TIMEOUT (1U << 0) /* 0xC10087: Lost Communication With BCM */
#define NVM_DTC_BIT_CAN_BUS_ERR (1U << 1) /* 0xC07388: Control Module Communication Bus Off */

typedef struct
{
    uint8_t  eq_preset;    /* 0:FLAT 1:VOCAL 2:BASS */
    uint8_t  svc_enable;   /* 0:OFF  1:ON */
    uint32_t dtc_mask;     /* 历史 DTC 位图 */
    uint32_t write_count;  /* 累计落盘次数 */
} nvm_data_t;

/**
 * @brief 初始化瑞萨 8 KB Data Flash 并加载掉电保存的参数与 DTC
 */
bool drv_nvm_init(void);

/**
 * @brief 获取当前缓存的 NVM 参数快照
 */
void drv_nvm_get(nvm_data_t *out_data);

/**
 * @brief 更新 EQ 与 SVC 配置并立即落盘至 Data Flash
 */
bool drv_nvm_set_audio_cfg(uint8_t eq_preset, uint8_t svc_enable);

/**
 * @brief 置位指定 DTC 故障码（仅当该位此前未置位时才触发 Data Flash 写入，保护擦写寿命）
 */
bool drv_nvm_set_dtc(uint32_t dtc_bit);

/**
 * @brief 清除全部历史 DTC 并落盘（对应 UDS 0x14 服务）
 */
bool drv_nvm_clear_all_dtc(void);

#endif /* DRV_NVM_H_ */
