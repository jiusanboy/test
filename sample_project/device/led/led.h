#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize the light-source PWM output.
 * @return ESP_OK on success; a driver error if timer/channel setup fails.
 * @note Brightness is 0 (off) after init.
 */
esp_err_t led_init(void);

/**
 * @brief Set the light brightness.
 * @param percent Brightness 0..100, 0 is off; values above 100 are clamped.
 * @return ESP_OK on success; a driver error if the PWM write fails.
 */
esp_err_t led_set_percent(uint8_t percent);

/**
 * @brief Read the current brightness.
 * @return Brightness 0..100.
 */
uint8_t led_get_percent(void);

#ifdef __cplusplus
}
#endif
