/* Includes ------------------------------------------------------------------ */

#include "ui_input.h"

#include "esp_timer.h"
#include "key.h"

/* Defines ------------------------------------------------------------------- */

/* 双键同按 2 秒的组合检测:独立于各页自己的按键处理,事件照常转发 */
#define COMBO_HOLD_US 2000000

/* Variables ----------------------------------------------------------------- */

static lv_group_t *s_group;
static uint32_t s_last_key;
static bool s_need_release;
static void (*s_handler)(const key_event_t *event);
static bool s_key_down[KEY_NUM];
static int64_t s_both_since;
static bool s_combo_fired;
static void (*s_combo_handler)(void);

/* Private ------------------------------------------------------------------- */

static void combo_feed(const key_event_t *event)
{
    if (event->id >= KEY_NUM) {
        return;
    }
    if (event->action == KEY_ACTION_PRESS) {
        s_key_down[event->id] = true;
        if (s_key_down[KEY_0] && s_key_down[KEY_1]) {
            s_both_since = esp_timer_get_time();
            s_combo_fired = false;
        }
    } else if (event->action == KEY_ACTION_RELEASED ||
               event->action == KEY_ACTION_HOLD_RELEASED ||
               event->action == KEY_ACTION_REPEATED_RELEASED) {
        s_key_down[event->id] = false;
    }
}

static void combo_poll(void)
{
    if (!s_combo_fired && s_key_down[KEY_0] && s_key_down[KEY_1] &&
        esp_timer_get_time() - s_both_since >= COMBO_HOLD_US) {
        s_combo_fired = true;
        if (s_combo_handler) {
            s_combo_handler();
        }
    }
}

static void keypad_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    key_event_t event;

    (void)indev;
    if (s_handler) {
        data->state = LV_INDEV_STATE_RELEASED;
        if (key_receive(&event, 0) == ESP_OK) {
            combo_feed(&event);
            s_handler(&event);
        }
        combo_poll();
        return;
    }
    if (s_need_release) {
        data->key = s_last_key;
        data->state = LV_INDEV_STATE_RELEASED;
        s_need_release = false;
        combo_poll();
        return;
    }
    if (key_receive(&event, 0) != ESP_OK) {
        data->state = LV_INDEV_STATE_RELEASED;
        combo_poll();
        return;
    }
    combo_feed(&event);
    combo_poll();
    if (event.action != KEY_ACTION_RELEASED) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    data->key = (event.id == KEY_0) ? LV_KEY_NEXT : LV_KEY_ENTER;
    data->state = LV_INDEV_STATE_PRESSED;
    s_last_key = data->key;
    s_need_release = true;
}

/* Public -------------------------------------------------------------------- */

void ui_input_set_combo_handler(void (*handler)(void))
{
    s_combo_handler = handler;
}

void ui_input_set_handler(void (*handler)(const key_event_t *event))
{
    s_handler = handler;
}

void ui_input_init(void)
{
    s_group = lv_group_create();

    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(indev, keypad_read);
    lv_indev_set_group(indev, s_group);
}

void ui_input_bind_screen(lv_obj_t *screen)
{
    if (!s_group || !screen) {
        return;
    }
    lv_group_remove_all_objs(s_group);
    if (s_handler) {
        return;
    }
    uint32_t count = lv_obj_get_child_count(screen);
    for (uint32_t i = 0; i < count; i++) {
        lv_obj_t *child = lv_obj_get_child(screen, i);
        if (!lv_obj_check_type(child, &lv_button_class)) {
            continue;
        }
        lv_obj_set_style_outline_width(child, 4, LV_STATE_FOCUS_KEY);
        lv_obj_set_style_outline_color(child, lv_color_hex(0xE85D04), LV_STATE_FOCUS_KEY);
        lv_obj_set_style_outline_pad(child, 4, LV_STATE_FOCUS_KEY);
        lv_group_add_obj(s_group, child);
    }
    lv_obj_t *first = lv_group_get_obj_by_index(s_group, 0);
    if (first) {
        lv_group_focus_obj(first);
    }
}
