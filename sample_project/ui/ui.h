#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Hand the powered panel to LVGL: create the LVGL port task, register
 *        the display and key input, initialize the page stack, then play the
 *        boot animation and enter the measurement main page.
 * @return ESP_OK on success; a driver error if LVGL port setup fails.
 * @note Call after oled_init(). Missing or undecodable animation resources
 *       fall back to the main page directly.
 */
esp_err_t ui_init(void);

#ifdef __cplusplus
}
#endif
