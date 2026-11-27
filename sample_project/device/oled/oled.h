#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OLED_H_RES 466
#define OLED_V_RES 466

/**
 * @brief Power up the CO5300 panel, init the QSPI bus, and turn the display
 *        on at full brightness.
 * @return ESP_OK on success; otherwise the error of the failing step.
 */
esp_err_t oled_init(void);

/**
 * @brief Get the panel handle.
 * @return Panel handle; NULL before oled_init().
 */
esp_lcd_panel_handle_t oled_get_panel(void);

/**
 * @brief Get the panel IO handle.
 * @return IO handle; NULL before oled_init().
 */
esp_lcd_panel_io_handle_t oled_get_io(void);

/**
 * @brief Switch the pixel format: GRAY256 (camera preview) or RGB565 (normal UI).
 * @param on true for GRAY256; false for RGB565.
 * @return ESP_OK on success; ESP_ERR_INVALID_STATE before oled_init().
 * @note Must be switched back to RGB565 after the preview, otherwise UI
 *       colors are wrong.
 */
esp_err_t oled_set_gray256(bool on);

/**
 * @brief Wait for the DMA flush of one grayscale frame to finish.
 * @return ESP_OK on success; ESP_ERR_INVALID_STATE before oled_init().
 * @note Blocks until the transfer completes.
 */
esp_err_t oled_flush_wait(void);

#ifdef __cplusplus
}
#endif
