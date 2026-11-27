/*
 * 控制协议的寄存器表:协议层(cdc_protocol.c)不直接调用摄像头/光源/温度/存储接口,
 * 上位机可读写的参数和可读的状态都经这张表进出。地址定义见 regs.h,协议见 docs/protocol.md。
 */

/* Includes ------------------------------------------------------------------ */
#include "regs.h"

#include <stdbool.h>
#include <stddef.h>

#include "camera.h"
#include "led.h"
#include "pc_host.h"
#include "storage.h"
#include "thermo.h"

/* Types --------------------------------------------------------------------- */

typedef struct {
    uint16_t addr;
    bool writable;
    uint32_t min;
    uint32_t max;
    uint32_t (*get)(void);
    esp_err_t (*set)(uint32_t value);
} reg_entry_t;

/* Private ------------------------------------------------------------------- */

static uint32_t get_exposure(void)
{
    return cam_get_exposure_us();
}

static esp_err_t set_exposure(uint32_t value)
{
    esp_err_t err = cam_set_exposure_us(value);

    if (err == ESP_OK) {
        /* 存回读值:曝光会被传感器量化,记硬件实际生效的那个数。 */
        err = storage_save_value(STORAGE_ITEM_EXPOSURE_US, cam_get_exposure_us());
    }
    return err;
}

static uint32_t get_gain(void)
{
    return (uint32_t)cam_get_gain_x10();
}

static esp_err_t set_gain(uint32_t value)
{
    esp_err_t err = cam_set_gain_x10((int)value);

    if (err == ESP_OK) {
        err = storage_save_value(STORAGE_ITEM_GAIN_X10, (uint32_t)cam_get_gain_x10());
    }
    return err;
}

static uint32_t get_led(void)
{
    return led_get_percent();
}

static esp_err_t set_led(uint32_t value)
{
    esp_err_t err = led_set_percent((uint8_t)value);

    if (err == ESP_OK) {
        err = storage_save_value(STORAGE_ITEM_LED_PERCENT, led_get_percent());
    }
    return err;
}

static uint32_t get_preview(void)
{
    return pc_host_bulk_preview_on() ? 1u : 0u;
}

static esp_err_t set_preview(uint32_t value)
{
    pc_host_bulk_set_preview(value != 0u);
    return ESP_OK;
}

static uint32_t get_temp(void)
{
    int temp = THERMO_TEMP_INVALID;

    thermo_get(NULL, NULL, &temp);
    /* i32 语义,线上按 u32 小端传,上位机按有符号解读。 */
    return (uint32_t)(int32_t)temp;
}

static uint32_t get_frame_us(void)
{
    return cam_get_frame_us();
}

static uint32_t get_frames(void)
{
    uint32_t frames = 0;

    cam_stat(&frames, NULL);
    return frames;
}

static uint32_t get_csi_err(void)
{
    uint32_t csi_err = 0;

    cam_stat(NULL, &csi_err);
    return csi_err;
}

static uint32_t get_usb_sent(void)
{
    uint32_t sent = 0;

    pc_host_bulk_stat(&sent, NULL);
    return sent;
}

static uint32_t get_usb_skip(void)
{
    uint32_t skip = 0;

    pc_host_bulk_stat(NULL, &skip);
    return skip;
}

static bool value_in_range(const reg_entry_t *entry, uint32_t value)
{
    /* 曝光上限随摄像头能力走,表里 max 填 0 的项取运行期值。 */
    uint32_t max = (entry->max != 0u) ? entry->max : cam_get_max_exp_us();

    return value >= entry->min && value <= max;
}

/* Variables ----------------------------------------------------------------- */

/* 地址、读写属性、范围、后端。 */
static const reg_entry_t s_regs[] = {
    {REG_EXPOSURE_US, true, 1u, 0u, get_exposure, set_exposure},
    {REG_GAIN_X10, true, STORAGE_GAIN_X10_MIN, STORAGE_GAIN_X10_MAX, get_gain, set_gain},
    {REG_LED_PERCENT, true, 0u, STORAGE_LED_PERCENT_MAX, get_led, set_led},
    {REG_PREVIEW_ON, true, 0u, 1u, get_preview, set_preview},
    {REG_TEMP_C_X100, false, 0u, 0u, get_temp, NULL},
    {REG_FRAME_US, false, 0u, 0u, get_frame_us, NULL},
    {REG_FRAMES, false, 0u, 0u, get_frames, NULL},
    {REG_CSI_ERR, false, 0u, 0u, get_csi_err, NULL},
    {REG_USB_SENT, false, 0u, 0u, get_usb_sent, NULL},
    {REG_USB_SKIP, false, 0u, 0u, get_usb_skip, NULL},
};

/* find_reg 要用上面的表,只能放在这里(归 Private 语义,位置在 Variables 区)。 */
static const reg_entry_t *find_reg(uint16_t addr)
{
    for (size_t i = 0; i < sizeof(s_regs) / sizeof(s_regs[0]); i++) {
        if (s_regs[i].addr == addr) {
            return &s_regs[i];
        }
    }
    return NULL;
}

/* Public -------------------------------------------------------------------- */

esp_err_t regs_read(uint16_t addr, uint8_t count, uint32_t *values)
{
    if (!values || count == 0u || count > REGS_BATCH_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    for (uint8_t i = 0; i < count; i++) {
        const reg_entry_t *entry = find_reg((uint16_t)(addr + i));

        if (!entry) {
            return ESP_ERR_NOT_FOUND;
        }
        values[i] = entry->get();
    }
    return ESP_OK;
}

esp_err_t regs_write(uint16_t addr, uint8_t count, const uint32_t *values)
{
    if (!values || count == 0u || count > REGS_BATCH_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 1) 整批校验:地址存在、可写、值在范围内。全部通过才落笔。 */
    for (uint8_t i = 0; i < count; i++) {
        const reg_entry_t *entry = find_reg((uint16_t)(addr + i));

        if (!entry) {
            return ESP_ERR_NOT_FOUND;
        }
        if (!entry->writable) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (!value_in_range(entry, values[i])) {
            return ESP_ERR_INVALID_ARG;
        }
    }

    /* 2) 逐项生效。硬件失败时前面的项已生效,返回第一个错误。 */
    for (uint8_t i = 0; i < count; i++) {
        const reg_entry_t *entry = find_reg((uint16_t)(addr + i));
        esp_err_t err = entry->set(values[i]);

        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
