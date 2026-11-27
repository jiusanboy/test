#pragma once

#include "ui_manager.h"

/**
 * @brief Get the brightness page object.
 * @return Static page object, reusable for ui_manager_push().
 * @note Keys: KEY0 decreases, KEY1 increases; hold KEY0 for 1 s to go back.
 *       Changes apply immediately and persist across power cycles.
 */
ui_page_t *brightness_screen_page_create(void);
