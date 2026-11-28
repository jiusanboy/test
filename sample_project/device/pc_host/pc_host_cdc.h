#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Write bytes to the CDC port (transport only, no framing).
 * @param data Data pointer, must not be NULL.
 * @param n Byte count.
 * @return Bytes actually written, possibly less than n (peer stopped reading
 *         or ~800 ms timeout).
 * @note Blocks while waiting for the peer to read.
 */
size_t pc_host_cdc_write(const void *data, size_t n);

/** Called once per received byte. */
typedef void (*pc_host_cdc_rx_fn)(uint8_t ch);

/**
 * @brief Register the RX handler invoked by the CDC task.
 * @param rx Called once per received byte; the task waits while NULL.
 * @note Handler runs in the CDC task context, not in the USB stack task.
 *       No callback when there is no data (same as a normal UART).
 */
void pc_host_cdc_register(pc_host_cdc_rx_fn rx);

/**
 * @brief Create the CDC task and its sync semaphore.
 * @return ESP_OK on success; ESP_ERR_NO_MEM on resource shortage.
 * @note Internal: called by pc_host_start() only, after the USB stack task runs.
 */
esp_err_t pc_host_cdc_start_task(void);

#ifdef __cplusplus
}
#endif
