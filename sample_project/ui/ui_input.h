#pragma once

#include "key.h"
#include "lvgl.h"

/**
 * @brief Let the current page take over the keys.
 * @param handler Key event callback; non-NULL makes this page handle keys
 *        itself instead of feeding them to LVGL focus navigation.
 *        Pass NULL to restore focus navigation. Pages typically set this in
 *        on_enter and clear it in on_exit.
 */
void ui_input_set_handler(void (*handler)(const key_event_t *event));

/**
 * @brief Register a both-keys-pressed combo callback.
 * @param handler Fires once when both keys have been held together for 2 s;
 *        re-arms after release. Independent of per-page key handling.
 */
void ui_input_set_combo_handler(void (*handler)(void));

/**
 * @brief Initialize key input: bridge key events into the LVGL keypad input
 *        device and enable combo detection.
 * @note Called by ui_init().
 */
void ui_input_init(void);

/**
 * @brief Bind an LVGL screen to the key focus group.
 * @param screen Screen object to bind.
 * @note Focus navigation only works while no page has taken over the keys
 *       (ui_input_set_handler() is NULL).
 */
void ui_input_bind_screen(lv_obj_t *screen);
