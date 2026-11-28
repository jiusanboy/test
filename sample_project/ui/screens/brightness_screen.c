/* Includes ------------------------------------------------------------------ */

#include "brightness_screen.h"

#include "cdc_protocol.h"
#include "led.h"
#include "regs.h"
#include "storage.h"
#include "ui_input.h"
#include "ui_manager.h"

/*
 * 这一页不走首页的“KEY0 换焦点 / KEY1 确认”。
 * KEY0 短按、连按：每次 -5%。按住满 1 秒回到上一页，这次不改亮度。
 * KEY1 短按、连按：每次 +5%。
 * 上位机改的是同一路亮度，定时器把进度条拉齐。
 */

/* Defines ------------------------------------------------------------------- */

/* 短按/连按一次的亮度步进，单位 %。 */
#define BRIGHTNESS_STEP_PCT      5
/* KEY0 按住满这么多毫秒只返回、不改亮度。 */
#define BRIGHTNESS_BACK_HOLD_MS  1000

/* Variables ----------------------------------------------------------------- */

static lv_obj_t *s_bar;
static lv_obj_t *s_pct;
static lv_timer_t *s_timer;
static uint8_t s_shown;
static bool s_leaving;

/* Private ------------------------------------------------------------------- */

static void brightness_show(void)
{
    uint8_t pct = led_get_percent();

    s_shown = pct;
    if (s_bar) {
        lv_bar_set_value(s_bar, pct, LV_ANIM_OFF);
    }
    if (s_pct) {
        lv_label_set_text_fmt(s_pct, "%u%%", (unsigned)pct);
    }
}

static void brightness_set(int pct)
{
    if (pct < 0) {
        pct = 0;
    }
    if (pct > STORAGE_LED_PERCENT_MAX) {
        pct = STORAGE_LED_PERCENT_MAX;
    }
    led_set_percent((uint8_t)pct);
    (void)storage_save_value(STORAGE_ITEM_LED_PERCENT, led_get_percent());
    protocol_cdc_send(PROTOCOL_CDC_MSG_EVENT, REG_LED_PERCENT, led_get_percent());
    brightness_show();
}

static void brightness_back(void *unused)
{
    (void)unused;
    ui_manager_back();
}

static bool brightness_is_tap(const key_event_t *event)
{
    if (event->action == KEY_ACTION_RELEASED || event->action == KEY_ACTION_REPEATED_PRESS) {
        return true;
    }
    /* 按住没到 1 秒就松开，仍算一次短按。满 1 秒的那次只用于返回。 */
    return event->action == KEY_ACTION_HOLD_RELEASED && event->extra < BRIGHTNESS_BACK_HOLD_MS;
}

static void brightness_on_key(const key_event_t *event)
{
    if (s_leaving || !event) {
        return;
    }
    if (event->id == KEY_0 && event->action == KEY_ACTION_HOLDING && event->extra >= BRIGHTNESS_BACK_HOLD_MS) {
        s_leaving = true;
        lv_async_call(brightness_back, NULL);
        return;
    }
    if (!brightness_is_tap(event)) {
        return;
    }
    if (event->id == KEY_0) {
        brightness_set((int)led_get_percent() - BRIGHTNESS_STEP_PCT);
    } else if (event->id == KEY_1) {
        brightness_set((int)led_get_percent() + BRIGHTNESS_STEP_PCT);
    }
}

static void brightness_tick(lv_timer_t *timer)
{
    (void)timer;
    if (led_get_percent() != s_shown) {
        brightness_show();
    }
}

static void brightness_back_click(lv_event_t *e)
{
    (void)e;
    if (!s_leaving) {
        s_leaving = true;
        ui_manager_back();
    }
}

static void brightness_on_create(ui_page_t *page, void *param)
{
    lv_obj_t *scr;
    lv_obj_t *title;
    lv_obj_t *help;
    lv_obj_t *btn;
    lv_obj_t *back;

    (void)param;
    s_leaving = false;
    scr = lv_obj_create(NULL);
    page->container = scr;
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    title = lv_label_create(scr);
    lv_label_set_translation_tag(title, "brightness");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 52);

    s_pct = lv_label_create(scr);
    lv_obj_align(s_pct, LV_ALIGN_CENTER, 0, -72);

    s_bar = lv_bar_create(scr);
    lv_obj_set_size(s_bar, 300, 28);
    lv_bar_set_range(s_bar, 0, 100);
    lv_obj_align(s_bar, LV_ALIGN_CENTER, 0, -16);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(0xD0D0D0), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(0xE85D04), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_bar, 8, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar, 8, LV_PART_INDICATOR);

    help = lv_label_create(scr);
    lv_label_set_translation_tag(help, "led_help");
    lv_obj_set_style_text_align(help, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(help, LV_ALIGN_CENTER, 0, 48);

    btn = lv_button_create(scr);
    lv_obj_set_size(btn, 160, 48);
    lv_obj_align(btn, LV_ALIGN_BOTTOM_MID, 0, -36);
    lv_obj_add_event_cb(btn, brightness_back_click, LV_EVENT_CLICKED, NULL);
    back = lv_label_create(btn);
    lv_label_set_translation_tag(back, "back");
    lv_obj_center(back);

    brightness_show();
}

static void brightness_on_enter(ui_page_t *page, void *param)
{
    (void)page;
    (void)param;
    s_leaving = false;
    ui_input_set_handler(brightness_on_key);
    if (!s_timer) {
        s_timer = lv_timer_create(brightness_tick, 200, NULL);
    }
    brightness_show();
}

static void brightness_on_exit(ui_page_t *page)
{
    (void)page;
    ui_input_set_handler(NULL);
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
}

static void brightness_on_destroy(ui_page_t *page)
{
    s_bar = NULL;
    s_pct = NULL;
    ui_page_delete_container(page);
}

static ui_page_t s_page = {
    .name = "brightness",
    .on_create = brightness_on_create,
    .on_enter = brightness_on_enter,
    .on_exit = brightness_on_exit,
    .on_destroy = brightness_on_destroy,
};

/* Public -------------------------------------------------------------------- */

ui_page_t *brightness_screen_page_create(void)
{
    return &s_page;
}
