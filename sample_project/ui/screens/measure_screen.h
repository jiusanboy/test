#pragma once

#include "ui_manager.h"

/**
 * @brief Get the measurement main-page object (root of the page stack).
 * @return Static page object, reusable for ui_manager_push().
 * @note The refractive index is a placeholder; temperature refreshes every
 *       250 ms and shows "--" when invalid or not sampled yet.
 */
ui_page_t *measure_screen_page_create(void);
