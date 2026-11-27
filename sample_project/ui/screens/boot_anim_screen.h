#pragma once

#include "esp_err.h"

/**
 * @brief Play the boot logo animation: decode the embedded JPEG frames and
 *        loop them full-screen for about 4.5 s.
 * @return ESP_OK when playback started; ESP_FAIL on missing resources or
 *         allocation failure (the main UI is entered directly in that case).
 * @note Call with the LVGL lock held (from ui_init()).
 * @note When playback ends or any step fails, ui_manager_init() is called to
 *       enter the main UI; the animation screen is never stuck.
 */
esp_err_t boot_anim_start(void);
