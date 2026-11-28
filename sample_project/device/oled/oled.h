#pragma once

#include <stdbool.h>
#include <stdint.h>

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
 *        on at full brightness (RGB565).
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
 * @brief Draw a rectangle of RGB565 pixels (no wait for DMA completion).
 * @param x_start Left X (inclusive).
 * @param y_start Top Y (inclusive).
 * @param x_end Right X (exclusive), same convention as esp_lcd_panel_draw_bitmap.
 * @param y_end Bottom Y (exclusive).
 * @param color_data Pixel buffer in panel wire order (see CONFIG_UI_SWAP_BYTES).
 * @return ESP_OK on success; ESP_ERR_INVALID_STATE before oled_init().
 * @note After one or more draws, call oled_draw_end() before the next full-frame
 *       reliance or overlapping update.
 */
esp_err_t oled_draw_bitmap(int x_start, int y_start, int x_end, int y_end,
                           const void *color_data);

/**
 * @brief Wait until queued draw DMA has finished (QSPI NOP via panel IO).
 * @return ESP_OK on success; ESP_ERR_INVALID_STATE before oled_init().
 */
esp_err_t oled_draw_end(void);

#ifdef __cplusplus
}
#endif
