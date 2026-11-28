#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Switch the Bulk RAW10 stream on or off.
 * @param on true to start sending the latest frames; false to stop.
 */
void pc_host_bulk_sw(bool on);

/**
 * @brief Whether the Bulk stream is on.
 * @return true while the stream is on.
 */
bool pc_host_bulk_is_on(void);

/**
 * @brief Create the Bulk send task and its sync semaphore.
 * @return ESP_OK on success; ESP_ERR_NO_MEM on resource shortage.
 * @note Internal: called by pc_host_start() only, after the USB stack task runs.
 */
esp_err_t pc_host_bulk_start_task(void);

#ifdef __cplusplus
}
#endif
