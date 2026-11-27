/* Includes ------------------------------------------------------------------ */

#include "measure_screen.h"

#include <stdio.h>
#include <stdlib.h>

#include "esp_log.h"
#include "lvgl.h"
#include "thermo.h"

/*
 * 主界面(开机动画之后落在这里):
 *   Refractive Index  --(折光读数,暂未标定,占位)
 *   READY(大字)
 *   Liquid Temp  实时温度(thermo,250ms 刷新)
 *   页脚两行操作提示
 * 默认字体(Montserrat)没有中文,全页英文;READY 用 48 号,标签/数值 28,页脚 14。
 * 两个按键同时按住 2 秒:进入菜单页(home);再按 2 秒:回到本页(见 ui_input/ui.c)。
 */

/* Defines ------------------------------------------------------------------- */

/* 各元素纵向位置(466x466 圆屏,水平一律居中) */
#define Y_REFRACT_LABEL 70
#define Y_REFRACT_VALUE 112
#define Y_READY         172
#define Y_TEMP_LABEL    288
#define Y_TEMP_VALUE    330
#define Y_FOOTER1       396
#define Y_FOOTER2       420

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "measure";

static lv_obj_t *s_temp_val;
static lv_timer_t *s_temp_timer;
static int s_shown_temp = 0x7fffffff;
static bool s_shown_invalid = false;

/* Private ------------------------------------------------------------------- */

static lv_obj_t *add_text(lv_obj_t *parent, const char *text, const lv_font_t *font, lv_coord_t y)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_white(), 0);
    lv_label_set_text(label, text);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, y);
    return label;
}

static void temp_refresh(void)
{
    char buf[16];
    int t = THERMO_TEMP_INVALID;
    bool invalid;

    thermo_get(NULL, NULL, &t);
    invalid = (t == THERMO_TEMP_INVALID);
    if (invalid == s_shown_invalid && t == s_shown_temp) {
        return;
    }
    s_shown_invalid = invalid;
    s_shown_temp = t;
    if (invalid) {
        lv_label_set_text(s_temp_val, "--");
    } else {
        snprintf(buf, sizeof(buf), "%d.%d", t / 100, abs(t % 100) / 10);
        lv_label_set_text(s_temp_val, buf);
    }
}

static void temp_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    temp_refresh();
}

static void measure_on_create(ui_page_t *page, void *param)
{
    lv_obj_t *scr;

    (void)param;
    scr = lv_obj_create(NULL);
    page->container = scr;
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(scr, 0, 0);

    add_text(scr, "Refractive Index", &lv_font_montserrat_28, Y_REFRACT_LABEL);
    add_text(scr, "--", &lv_font_montserrat_28, Y_REFRACT_VALUE); /* 折光读数:标定功能未上,占位 */
    add_text(scr, "READY", &lv_font_montserrat_48, Y_READY);
    add_text(scr, "Liquid Temp", &lv_font_montserrat_28, Y_TEMP_LABEL);
    s_temp_val = add_text(scr, "--", &lv_font_montserrat_28, Y_TEMP_VALUE);
    add_text(scr, "Short press KEY: Read", &lv_font_montserrat_14, Y_FOOTER1);
    add_text(scr, "Hold KEY0+KEY1 2s: Menu", &lv_font_montserrat_14, Y_FOOTER2);
}

static void measure_on_enter(ui_page_t *page, void *param)
{
    (void)page;
    (void)param;
    s_shown_temp = 0x7fffffff;
    s_shown_invalid = false;
    temp_refresh();
    s_temp_timer = lv_timer_create(temp_timer_cb, 250, NULL);
    ESP_LOGI(TAG, "measure enter");
}

static void measure_on_exit(ui_page_t *page)
{
    (void)page;
    if (s_temp_timer) {
        lv_timer_delete(s_temp_timer);
        s_temp_timer = NULL;
    }
}

static void measure_on_destroy(ui_page_t *page)
{
    measure_on_exit(page);
    ui_page_delete_container(page);
}

static ui_page_t s_page = {
    .name = "measure",
    .on_create = measure_on_create,
    .on_enter = measure_on_enter,
    .on_exit = measure_on_exit,
    .on_destroy = measure_on_destroy,
};

/* Public -------------------------------------------------------------------- */

ui_page_t *measure_screen_page_create(void)
{
    return &s_page;
}
