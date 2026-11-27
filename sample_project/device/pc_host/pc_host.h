#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Open the USB device: a CDC port plus a vendor Bulk image pipe.
 * @return ESP_OK on success; a driver error if USB setup fails.
 * @note Call after cam_init().
 */
esp_err_t pc_host_init(void);

/**
 * @brief Start the USB stack task and the Bulk send task.
 * @return ESP_OK on success; ESP_ERR_NO_MEM on resource shortage.
 * @note Call after pc_host_init().
 */
esp_err_t pc_host_start(void);

/**
 * @brief Take one byte from the CDC receive ring buffer (transport only, no framing).
 * @return 0..255 byte value; -1 when no data. Never blocks.
 */
int pc_host_cdc_getchar(void);

/**
 * @brief Write bytes to the CDC port (transport only, no framing).
 * @param data Data pointer, must not be NULL.
 * @param n Byte count.
 * @return Bytes actually written, possibly less than n (peer stopped reading
 *         or ~800 ms timeout).
 * @note Blocks while waiting for the peer to read.
 */
size_t pc_host_cdc_write(const void *data, size_t n);

/**
 * @brief Switch the Bulk RAW10 preview stream on or off.
 * @param on true to start sending the latest frames; false to stop.
 */
void pc_host_bulk_set_preview(bool on);

/**
 * @brief Read the Bulk preview state.
 * @return true while the preview stream is on.
 */
bool pc_host_bulk_preview_on(void);

/**
 * @brief Read the Bulk send counters.
 * @param sent_n Output: frames sent, may be NULL.
 * @param skip_n Output: frames skipped because sending was too slow, may be NULL.
 */
void pc_host_bulk_stat(uint32_t *sent_n, uint32_t *skip_n);

#ifdef __cplusplus
}
#endif
