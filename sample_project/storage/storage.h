#pragma once

#include "esp_err.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Gain range in 0.1x units; brightness 0..100. */
#define STORAGE_GAIN_X10_MIN  10
#define STORAGE_GAIN_X10_MAX  155
#define STORAGE_LED_PERCENT_MAX  100

/* Parameters kept across power cycles. */
typedef enum {
    STORAGE_ITEM_EXPOSURE_US = 0,  /* exposure, us */
    STORAGE_ITEM_GAIN_X10,         /* gain, 0.1x */
    STORAGE_ITEM_LED_PERCENT,      /* brightness, % */
    STORAGE_ITEM_COUNT
} storage_item_e;

/**
 * @brief Initialize NVS and load the parameters. Defaults apply when no
 *        record exists; a corrupt record is reset to defaults.
 * @return ESP_OK on success; a driver error if NVS is unusable (hardware can
 *         still be changed, values just won't persist).
 */
esp_err_t storage_init(void);

/**
 * @brief Restore the defaults (exposure 20 ms, gain 3.9x, brightness 0)
 *        and write them to NVS.
 * @return ESP_OK on success; ESP_ERR_INVALID_STATE if NVS is unusable;
 *         otherwise a driver error.
 */
esp_err_t storage_factory_reset(void);

/**
 * @brief Read one stored parameter.
 * @param item Parameter item.
 * @param out_value Output value.
 * @return ESP_OK on success; ESP_ERR_NOT_FOUND when no record exists;
 *         ESP_ERR_INVALID_ARG on bad arguments.
 */
esp_err_t storage_get_value(storage_item_e item, uint32_t *out_value);

/**
 * @brief Record one parameter and write it to NVS.
 * @param item Parameter item.
 * @param value Value to store; the write is skipped when it matches the
 *        current in-memory value.
 * @return ESP_OK on success (including the skipped case);
 *         ESP_ERR_INVALID_STATE if NVS is unusable; otherwise a driver error.
 */
esp_err_t storage_save_value(storage_item_e item, uint32_t value);

#ifdef __cplusplus
}
#endif
