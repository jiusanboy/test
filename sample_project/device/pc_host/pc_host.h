#pragma once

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
 * @brief Start the USB stack task, CDC task and Bulk send task.
 * @return ESP_OK on success; ESP_ERR_NO_MEM on resource shortage.
 * @note Call after pc_host_init().
 */
esp_err_t pc_host_start(void);

#ifdef __cplusplus
}
#endif
