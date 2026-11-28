#pragma once

#include "ui_manager.h"

/**
 * @brief Get the camera preview page object.
 * @return Static page object, reusable for ui_manager_push().
 * @note Entering starts the RGB565 preview feed (RAW10 scaled to gray-as-RGB565).
 */
ui_page_t *camera_screen_page_create(void);
