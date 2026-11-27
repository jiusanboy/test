/* Includes ------------------------------------------------------------------ */

#include "ui.h"

#include "esp_check.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "boot_anim_screen.h"
#include "home_screen.h"
#include "measure_screen.h"
#include "oled.h"
#include "sdkconfig.h"
#include "ui_input.h"
#include "ui_manager.h"

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "ui";

/* Private ------------------------------------------------------------------- */

/* 跟 LVGL 的 label translation 示例同一张表：每个标签一行，先英文再中文。
 * 内置 Montserrat(14/28/48)没有中文字模，画不出汉字，所以固定用 en。 */
static void ui_text_init(void)
{
    static const char *const langs[] = {"en", "zh", NULL};
    static const char *const tags[] = {"camera", "brightness", "back", "led_help", NULL};
    static const char *const trans[] = {
        "Camera", "摄像头",
        "Brightness", "调光",
        "Back", "返回",
        "KEY0 -5%    KEY1 +5%\nHold KEY0 1s: Back", "KEY0 -5%    KEY1 +5%\n长按 KEY0 1秒返回",
    };

    lv_translation_add_static(langs, tags, trans);
    lv_translation_set_language("en");
}

/* 双键同按 2 秒:根页(测量主界面)<-> 菜单页(home);在更深层页面时直接退回根页 */
static void ui_nav_combo(void)
{
    if (ui_manager_top() == measure_screen_page_create()) {
        ui_manager_push(home_screen_page_create(), NULL);
    } else {
        ui_manager_pop_to_root();
    }
}

/* CO5300 要求写显存窗口的宽、高均为偶数(见 docs/co5300.md "开窗和写显存"),
 * 奇数窗口会让这一片像素错位倾斜。LVGL v9 没有 rounder_cb,改用
 * INVALIDATE_AREA 事件把脏矩形向外扩到偶数对齐。466x466 偶数屏上不会越界。 */
static void oled_area_rounder(lv_event_t *e)
{
    lv_area_t *area = lv_event_get_param(e);
    area->x1 &= ~1;
    area->y1 &= ~1;
    area->x2 |= 1;
    area->y2 |= 1;
}

/* Public -------------------------------------------------------------------- */

esp_err_t ui_init(void)
{
    /* 默认 7 KB。整屏图像每帧重画，栈会盖住 SPI DMA 的控制块。 */
    lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    lvgl_cfg.task_stack = 32768;
    ESP_RETURN_ON_ERROR(lvgl_port_init(&lvgl_cfg), TAG, "lvgl");

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = oled_get_io(),
        .panel_handle = oled_get_panel(),
        .buffer_size = OLED_H_RES * CONFIG_UI_DRAW_BUF_LINES,
        .double_buffer =
#if CONFIG_UI_DOUBLE_BUFFER
            true,
#else
            false,
#endif
        .hres = OLED_H_RES,
        .vres = OLED_V_RES,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .rotation = {
            .swap_xy = false,
            .mirror_x = false,
            .mirror_y = false,
        },
        .flags = {
            .buff_dma = 1,
            .buff_spiram = 1,
#if CONFIG_UI_SWAP_BYTES
            .swap_bytes = 1,
#else
            .swap_bytes = 0,
#endif
        },
    };
    if (!lvgl_port_add_disp(&disp_cfg)) {
        ESP_LOGE(TAG, "add display failed");
        return ESP_FAIL;
    }
    lv_display_add_event_cb(lv_display_get_default(), oled_area_rounder,
                            LV_EVENT_INVALIDATE_AREA, NULL);

    if (!lvgl_port_lock(0)) {
        return ESP_ERR_TIMEOUT;
    }
    ui_text_init();
    ui_input_init();
    ui_input_set_combo_handler(ui_nav_combo);
    /* 先播开机 Logo 动画,播完它自己会调 ui_manager_init() 进主页;
     * 资源有问题时它内部直接回退进主页。 */
    boot_anim_start();
    lvgl_port_unlock();
    ESP_LOGI(TAG, "home ready");
    return ESP_OK;
}
