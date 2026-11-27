/* Includes ------------------------------------------------------------------ */

#include "esp_check.h"
#include "esp_log.h"
#include "camera.h"
#include "cdc_protocol.h"
#include "key.h"
#include "led.h"
#include "oled.h"
#include "pc_host.h"
#include "storage.h"
#include "thermo.h"
#include "ui.h"

/* Public -------------------------------------------------------------------- */

/*
 * 启动策略(规范 7.1.2 的项目约定):
 * - 硬停(ESP_ERROR_CHECK): LED 光源、USB 协议栈。这两个起不来,整机无法工作。
 * - 降级继续(只记日志): storage(改的参数不掉电保存)、thermo(界面温度显示 "--")、
 *   key(按键无效,仍可由 USB 控制)、oled/ui(无屏,仍可由 USB 控制)、
 *   camera(无图像,LED/按键/界面仍可用)。
 * 降级模块的依赖方都做条件守卫: storage 失败则跳过参数恢复,
 * oled 失败则不建 ui,camera 失败则不启动帧统计任务。
 */
void app_main(void)
{
    esp_err_t store_err = storage_init();
    if (store_err != ESP_OK) {
        ESP_LOGE("main", "storage init failed: %s", esp_err_to_name(store_err));
    }

    ESP_ERROR_CHECK(led_init());
    if (store_err == ESP_OK) {
        uint32_t pct;

        /* 没有记录时 get 返回 NOT_FOUND,LED 保持上电默认。 */
        if (storage_get_value(STORAGE_ITEM_LED_PERCENT, &pct) == ESP_OK &&
            led_set_percent((uint8_t)pct) != ESP_OK) {
            ESP_LOGE("main", "restore led brightness failed");
        }
    }

    /* 热电偶没接上时只记一笔，后面的屏幕和 USB 继续。 */
    esp_err_t thermo_err = thermo_init();
    if (thermo_err != ESP_OK) {
        ESP_LOGE("main", "thermo init failed: %s", esp_err_to_name(thermo_err));
    }

    esp_err_t key_err = key_init();
    if (key_err != ESP_OK) {
        ESP_LOGE("main", "key init failed: %s", esp_err_to_name(key_err));
    }

    /* 屏没起来只记一笔，后面的摄像头和 USB 继续。 */
    esp_err_t oled_err = oled_init();
    if (oled_err != ESP_OK) {
        ESP_LOGE("main", "oled init failed: %s", esp_err_to_name(oled_err));
    } else {
        esp_err_t ui_err = ui_init();
        if (ui_err != ESP_OK) {
            ESP_LOGE("main", "ui init failed: %s", esp_err_to_name(ui_err));
        }
    }

    /* 传感器没应答时只记一笔，LED 和 USB 继续起来，不要 abort 重启。 */
    esp_err_t cam_err = cam_init();
    if (cam_err != ESP_OK) {
        ESP_LOGE("main", "camera init failed: %s", esp_err_to_name(cam_err));
    } else if (store_err == ESP_OK) {
        uint32_t value;
        esp_err_t err = ESP_OK;

        if (storage_get_value(STORAGE_ITEM_EXPOSURE_US, &value) == ESP_OK) {
            err = cam_set_exposure_us(value);
        }
        if (err == ESP_OK &&
            storage_get_value(STORAGE_ITEM_GAIN_X10, &value) == ESP_OK) {
            err = cam_set_gain_x10((int)value);
        }
        if (err != ESP_OK) {
            ESP_LOGE("main", "restore camera params failed: %s", esp_err_to_name(err));
        }
    }

    ESP_ERROR_CHECK(pc_host_init());
    if (cam_err == ESP_OK) {
        ESP_ERROR_CHECK(cam_start());
    }
    ESP_ERROR_CHECK(pc_host_start());
    ESP_ERROR_CHECK(protocol_cdc_start());
}
