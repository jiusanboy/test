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
 * @brief Read the cumulative frame and CSI error counters.
 * @param frame_n Output: completed DMA frames, may be NULL.
 * @param csi_err_n Output: CSI errors, may be NULL.
 */
void cam_stat(uint32_t *frame_n, uint32_t *csi_err_n);

/**
 * @brief Hold the latest completed frame; CSI stops writing to that buffer.
 * @param ptr Output: frame pointer, must not be NULL.
 * @param len Output: frame size in bytes, may be NULL.
 * @param frame_n Output: frame sequence number, may be NULL.
 * @return true if held; false if no completed frame yet or already held.
 * @note Must be released with cam_unhold_raw10(). CSI keeps capturing into
 *       the remaining buffers while a frame is held.
 */
bool cam_hold_raw10(const void **ptr, size_t *len, uint32_t *frame_n);

/**
 * @brief Release the frame held by cam_hold_raw10().
 */
void cam_unhold_raw10(void);

/**
 * @brief Hold the latest frame and sync [sync_off, sync_off+sync_len) to the CPU.
 * @param ptr Output: frame pointer, must not be NULL.
 * @param len Output: full frame size in bytes, may be NULL.
 * @param sync_off Sync start offset from the frame start.
 * @param sync_len Sync length; 0 syncs nothing (frame is only locked).
 * @param release Output: true if this call holds the frame and
 *        cam_view_release() is required; false if the frame is already held
 *        by USB and is read-only here. Must not be NULL.
 * @return true on success; false if no frame is available.
 */
bool cam_view_lock(const void **ptr, size_t *len, size_t sync_off, size_t sync_len, bool *release);

/**
 * @brief Release the frame held by cam_view_lock() (only when *release was true).
 */
void cam_view_release(void);

/**
 * @brief Sync [off, off+len) of the held frame to the CPU, in 4 KB chunks
 *        to keep interrupt-disabled periods short.
 * @param frame Frame pointer from cam_hold_raw10()/cam_view_lock().
 * @param off Start offset; out-of-range parts are clipped.
 * @param len Length; 0 returns immediately.
 */
void cam_raw10_sync(const void *frame, size_t off, size_t len);

/**
 * @brief Set a fixed exposure; auto exposure stays off.
 * @param us Exposure in microseconds, 1..cam_get_max_exp_us(); clamped when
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
 * @brief Read the current frame duration (follows VTS).
 * @return Frame duration in microseconds.
 */
uint32_t cam_get_frame_us(void);

/**
 * @brief Read the maximum allowed exposure.
 * @return Maximum exposure in microseconds.
 */
uint32_t cam_get_max_exp_us(void);

/**
 * @brief Set the exposure as a frame duty cycle.
 * @param percent Duty 1..100; 100 is the longest exposure that fits in one
 *        frame. Clamped when out of range.
 * @return Same as cam_set_exposure_us().
 */
esp_err_t cam_set_duty(int percent);

/**
 * @brief Read the current duty cycle.
 * @return Duty 1..100.
 */
int cam_get_duty(void);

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
