/*
 * 掉电保存:曝光/增益/亮度三项。
 * storage_init 初始化并读出,storage_get_value 读一项,
 * storage_save_value 记一项并写盘(没变不写),storage_factory_reset 恢复默认。
 */

/* Includes ------------------------------------------------------------------ */

#include "storage.h"

#include <string.h>
#include "esp_check.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

/* Defines ------------------------------------------------------------------- */

#define STORAGE_VERSION        2u
#define STORAGE_NAMESPACE      "storage"
#define STORAGE_KEY            "param"
#define STORAGE_EXP_DEFAULT_US 20000u
#define STORAGE_GAIN_DEFAULT   39u

/* Types --------------------------------------------------------------------- */

/* 掉电要保持的参数,内存缓存和 NVS 记录都是它。加字段往后追加并增加 version。 */
typedef struct {
    uint16_t version;
    uint16_t gain_x10;      /* 0.1 倍 */
    uint32_t exposure_us;
    uint8_t led_percent;
    uint8_t reserved[3];
} storage_param_t;

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "storage";

static storage_param_t s_param;
static bool s_nvs_ok;
static bool s_loaded;

/* Private ------------------------------------------------------------------- */

static void load_defaults(void)
{
    memset(&s_param, 0, sizeof(s_param));
    s_param.version = STORAGE_VERSION;
    s_param.exposure_us = STORAGE_EXP_DEFAULT_US;
    s_param.gain_x10 = STORAGE_GAIN_DEFAULT;
    s_param.led_percent = 0;
}

static bool param_ok(const storage_param_t *p, size_t len)
{
    return len == sizeof(storage_param_t) && p->version == STORAGE_VERSION &&
           p->exposure_us >= 1 && p->gain_x10 >= STORAGE_GAIN_X10_MIN &&
           p->gain_x10 <= STORAGE_GAIN_X10_MAX && p->led_percent <= STORAGE_LED_PERCENT_MAX;
}

static esp_err_t save_record(void)
{
    nvs_handle_t handle;
    esp_err_t err;

    if (!s_nvs_ok) {
        return ESP_ERR_INVALID_STATE;
    }
    err = nvs_open(STORAGE_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(handle, STORAGE_KEY, &s_param, sizeof(s_param));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err == ESP_OK) {
        s_loaded = true;
        ESP_LOGI(TAG, "已保存 曝光 %lu.%lu ms 增益 %u.%u x 亮度 %u%%",
                 (unsigned long)(s_param.exposure_us / 1000u),
                 (unsigned long)((s_param.exposure_us % 1000u) / 100u),
                 (unsigned)(s_param.gain_x10 / 10), (unsigned)(s_param.gain_x10 % 10),
                 (unsigned)s_param.led_percent);
    } else {
        ESP_LOGW(TAG, "参数写入失败 %s", esp_err_to_name(err));
    }
    return err;
}

static void load_record(void)
{
    nvs_handle_t handle;
    storage_param_t blob;
    size_t len = sizeof(blob);
    esp_err_t err;

    if (nvs_open(STORAGE_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        ESP_LOGI(TAG, "没有已保存的参数,沿用默认");
        return;
    }
    err = nvs_get_blob(handle, STORAGE_KEY, &blob, &len);
    nvs_close(handle);
    if (err != ESP_OK || !param_ok(&blob, len)) {
        ESP_LOGW(TAG, "参数记录不可用,恢复默认");
        (void)storage_factory_reset();
        return;
    }
    s_param = blob;
    s_loaded = true;
    ESP_LOGI(TAG, "读到参数 曝光 %lu.%lu ms 增益 %u.%u x 亮度 %u%%",
             (unsigned long)(blob.exposure_us / 1000u),
             (unsigned long)((blob.exposure_us % 1000u) / 100u),
             (unsigned)(blob.gain_x10 / 10), (unsigned)(blob.gain_x10 % 10),
             (unsigned)blob.led_percent);
}

/* Public -------------------------------------------------------------------- */

esp_err_t storage_init(void)
{
    esp_err_t err = nvs_flash_init();

    load_defaults();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "nvs erase");
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS 初始化失败 %s,本次修改不掉电保存", esp_err_to_name(err));
        return err;
    }
    s_nvs_ok = true;
    load_record();
    return ESP_OK;
}

esp_err_t storage_factory_reset(void)
{
    load_defaults();
    ESP_LOGI(TAG, "恢复默认参数");
    return save_record();
}

esp_err_t storage_get_value(storage_item_e item, uint32_t *out_value)
{
    if (!out_value) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_loaded) {
        return ESP_ERR_NOT_FOUND;
    }
    switch (item) {
    case STORAGE_ITEM_EXPOSURE_US:
        *out_value = s_param.exposure_us;
        return ESP_OK;
    case STORAGE_ITEM_GAIN_X10:
        *out_value = s_param.gain_x10;
        return ESP_OK;
    case STORAGE_ITEM_LED_PERCENT:
        *out_value = s_param.led_percent;
        return ESP_OK;
    default:
        return ESP_ERR_INVALID_ARG;
    }
}

esp_err_t storage_save_value(storage_item_e item, uint32_t value)
{
    switch (item) {
    case STORAGE_ITEM_EXPOSURE_US:
        if (s_param.exposure_us == value) {
            return ESP_OK;
        }
        s_param.exposure_us = value;
        break;
    case STORAGE_ITEM_GAIN_X10:
        if (s_param.gain_x10 == (uint16_t)value) {
            return ESP_OK;
        }
        s_param.gain_x10 = (uint16_t)value;
        break;
    case STORAGE_ITEM_LED_PERCENT:
        if (s_param.led_percent == (uint8_t)value) {
            return ESP_OK;
        }
        s_param.led_percent = (uint8_t)value;
        break;
    default:
        return ESP_ERR_INVALID_ARG;
    }
    return save_record();
}
