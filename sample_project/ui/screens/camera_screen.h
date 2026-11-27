#pragma once

#include "ui_manager.h"

/**
 * @brief Get the camera preview page object.
 * @return Static page object, reusable for ui_manager_push().
 * @note Entering switches the panel to GRAY256 and starts the preview feed;
 *       leaving restores RGB565.
 */
ui_page_t *camera_screen_page_create(void);
