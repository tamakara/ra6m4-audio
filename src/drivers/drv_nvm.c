#include "drivers/drv_nvm.h"

#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "hal_data.h"

#define DRV_NVM_DF_ADDR    (0x08000000U) /* RA6M4 Data Flash Block 0 起始地址 */
#define DRV_NVM_MAGIC      (0x5241364DU) /* "RA6M" */
#define DRV_NVM_VERSION    (1U)

/* 严格 32 字节（4 字节写入粒度整数倍，且位于单 64 字节擦除块内） */
typedef struct
{
    uint32_t magic;
    uint16_t version;
    uint8_t  eq_preset;
    uint8_t  svc_enable;
    uint32_t dtc_mask;
    uint32_t write_count;
    uint32_t reserved[3];
    uint32_t crc32;
} nvm_record_t;

static SemaphoreHandle_t s_nvm_mutex = NULL;
static nvm_data_t        s_cache     = {0};
static bool              s_inited    = false;

static uint32_t calc_crc32(const uint8_t *buf, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFU;
    for (uint32_t i = 0U; i < len; i++)
    {
        crc ^= (uint32_t) buf[i];
        for (uint8_t b = 0U; b < 8U; b++)
        {
            if (0U != (crc & 1U))
            {
                crc = (crc >> 1U) ^ 0xEDB88320U;
            }
            else
            {
                crc >>= 1U;
            }
        }
    }
    return ~crc;
}

static bool nvm_flush_locked(void)
{
    nvm_record_t rec;
    memset(&rec, 0, sizeof(rec));
    rec.magic       = DRV_NVM_MAGIC;
    rec.version     = DRV_NVM_VERSION;
    rec.eq_preset   = s_cache.eq_preset;
    rec.svc_enable  = s_cache.svc_enable;
    rec.dtc_mask    = s_cache.dtc_mask;
    rec.write_count = s_cache.write_count + 1U;
    rec.crc32       = calc_crc32((const uint8_t *) &rec, (uint32_t) (sizeof(rec) - sizeof(rec.crc32)));

    fsp_err_t err = g_flash0.p_api->erase(g_flash0.p_ctrl, DRV_NVM_DF_ADDR, 1U);
    if (FSP_SUCCESS != err)
    {
        return false;
    }

    err = g_flash0.p_api->write(g_flash0.p_ctrl, (uint32_t) &rec, DRV_NVM_DF_ADDR, sizeof(rec));
    if (FSP_SUCCESS != err)
    {
        return false;
    }

    s_cache.write_count = rec.write_count;
    return true;
}

static void nvm_load_defaults(void)
{
    s_cache.eq_preset   = 0U; /* FLAT */
    s_cache.svc_enable  = 1U; /* 默认开启 SVC */
    s_cache.dtc_mask    = 0U;
    s_cache.write_count = 0U;
}

bool drv_nvm_init(void)
{
    if (s_inited)
    {
        return true;
    }

    s_nvm_mutex = xSemaphoreCreateMutex();
    if (NULL == s_nvm_mutex)
    {
        return false;
    }

    fsp_err_t err = g_flash0.p_api->open(g_flash0.p_ctrl, g_flash0.p_cfg);
    if (FSP_SUCCESS != err)
    {
        return false;
    }

    /* RA6M4 Data Flash 带 ECC：先 BlankCheck 确认非空再按地址读取 */
    flash_result_t blank = FLASH_RESULT_BLANK;
    err = g_flash0.p_api->blankCheck(g_flash0.p_ctrl, DRV_NVM_DF_ADDR, sizeof(nvm_record_t), &blank);

    bool valid = false;
    if ((FSP_SUCCESS == err) && (FLASH_RESULT_NOT_BLANK == blank))
    {
        nvm_record_t rec;
        memcpy(&rec, (const void *) DRV_NVM_DF_ADDR, sizeof(rec));
        uint32_t expected_crc = calc_crc32((const uint8_t *) &rec, (uint32_t) (sizeof(rec) - sizeof(rec.crc32)));

        if ((DRV_NVM_MAGIC == rec.magic) &&
            (DRV_NVM_VERSION == rec.version) &&
            (expected_crc == rec.crc32) &&
            (rec.eq_preset <= 2U) &&
            (rec.svc_enable <= 1U))
        {
            s_cache.eq_preset   = rec.eq_preset;
            s_cache.svc_enable  = rec.svc_enable;
            s_cache.dtc_mask    = rec.dtc_mask;
            s_cache.write_count = rec.write_count;
            valid = true;
        }
    }

    if (!valid)
    {
        nvm_load_defaults();
        (void) nvm_flush_locked();
    }

    s_inited = true;
    return true;
}

void drv_nvm_get(nvm_data_t *out_data)
{
    if ((!s_inited) || (NULL == out_data))
    {
        return;
    }

    if (pdTRUE == xSemaphoreTake(s_nvm_mutex, pdMS_TO_TICKS(100U)))
    {
        *out_data = s_cache;
        (void) xSemaphoreGive(s_nvm_mutex);
    }
}

bool drv_nvm_set_audio_cfg(uint8_t eq_preset, uint8_t svc_enable)
{
    if ((!s_inited) || (eq_preset > 2U) || (svc_enable > 1U))
    {
        return false;
    }

    bool ok = false;
    if (pdTRUE == xSemaphoreTake(s_nvm_mutex, pdMS_TO_TICKS(200U)))
    {
        s_cache.eq_preset  = eq_preset;
        s_cache.svc_enable = svc_enable;
        ok = nvm_flush_locked();
        (void) xSemaphoreGive(s_nvm_mutex);
    }
    return ok;
}

bool drv_nvm_set_dtc(uint32_t dtc_bit)
{
    if ((!s_inited) || (0U == dtc_bit))
    {
        return false;
    }

    bool ok = true;
    if (pdTRUE == xSemaphoreTake(s_nvm_mutex, pdMS_TO_TICKS(200U)))
    {
        if (0U == (s_cache.dtc_mask & dtc_bit))
        {
            s_cache.dtc_mask |= dtc_bit;
            ok = nvm_flush_locked();
        }
        (void) xSemaphoreGive(s_nvm_mutex);
    }
    return ok;
}

bool drv_nvm_clear_all_dtc(void)
{
    if (!s_inited)
    {
        return false;
    }

    bool ok = true;
    if (pdTRUE == xSemaphoreTake(s_nvm_mutex, pdMS_TO_TICKS(200U)))
    {
        if (0U != s_cache.dtc_mask)
        {
            s_cache.dtc_mask = 0U;
            ok = nvm_flush_locked();
        }
        (void) xSemaphoreGive(s_nvm_mutex);
    }
    return ok;
}
