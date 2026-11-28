#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CAM_FRAME_W    2592
#define CAM_FRAME_H    1944
#define CAM_RAW10_BPP  10
/* Max fixed exposure; protocol REG_EXPOSURE_US and cam_set_exposure_us agree. */
#define CAM_EXP_MAX_US 200000UL

/**
 * @brief Power up the MIPI PHY, reset and probe the OV5645, configure
 *        2592x1944 RAW10, and enable the CSI interface and stream.
 * @return ESP_OK on success; otherwise the error of the failing step.
 * @note If the sensor does not respond, probing retries every 500 ms and
 *       this call does not return.
 */
esp_err_t cam_init(void);

/**
 * @brief Start the frame-statistics task.
 * @return ESP_OK on success; ESP_ERR_NO_MEM if the task cannot be created.
 * @note Call after cam_init().
 */
esp_err_t cam_start(void);

/**
 * @brief Hold the latest completed frame; CSI stops writing to that buffer.
 * @param ptr Output: frame pointer, must not be NULL.
 * @param len Output: frame size in bytes, may be NULL.
 * @param frame_n Output: frame sequence number, may be NULL.
 * @return true if held; false if no completed frame yet or already held
 *         (e.g. Bulk is sending — preview should skip this tick).
 * @note Must be released with cam_unhold_raw10(). Call cam_raw10_sync() for
 *       the spans the CPU will read. Only one holder at a time (Bulk wins).
 */
bool cam_hold_raw10(const void **ptr, size_t *len, uint32_t *frame_n);

/**
 * @brief Release the frame held by cam_hold_raw10().
 */
void cam_unhold_raw10(void);

/**
 * @brief Sync [off, off+len) of the held frame to the CPU, in 4 KB chunks
 *        to keep interrupt-disabled periods short.
 * @param frame Frame pointer from cam_hold_raw10().
 * @param off Start offset; out-of-range parts are clipped.
 * @param len Length; 0 returns immediately.
 */
void cam_raw10_sync(const void *frame, size_t off, size_t len);

/**
 * @brief Set a fixed exposure; auto exposure stays off.
 * @param us Exposure in microseconds, 1..CAM_EXP_MAX_US; clamped when
 *        out of range. Exposures longer than one frame extend the total line
 *        count (VTS) and the frame rate drops accordingly.
 * @return ESP_OK on success; ESP_ERR_INVALID_STATE before cam_init().
 */
esp_err_t cam_set_exposure_us(uint32_t us);

/**
 * @brief Read the actual exposure (after clamping and quantization).
 * @return Exposure in microseconds.
 */
uint32_t cam_get_exposure_us(void);

/**
 * @brief Set the gain; auto gain stays off.
 * @param x10 Gain in 0.1x units: 10 = 1.0x, 39 = 3.9x, up to 155 = 15.5x.
 *        Clamped when out of range.
 * @return ESP_OK on success; ESP_ERR_INVALID_STATE before cam_init().
 */
esp_err_t cam_set_gain_x10(int x10);

/**
 * @brief Read the current gain.
 * @return Gain in 0.1x units.
 */
int cam_get_gain_x10(void);

#ifdef __cplusplus
}
#endif
