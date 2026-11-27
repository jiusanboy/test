#pragma once

#include "ui_manager.h"

/**
 * @brief Get the menu page object (Camera and Brightness entries).
 * @return Static page object, reusable for ui_manager_push().
 */
ui_page_t *home_screen_page_create(void);
