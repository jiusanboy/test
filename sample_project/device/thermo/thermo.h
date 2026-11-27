#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* temp_c_x100 of thermo_get() reads this sentinel before the first sample or
 * when out of range (-40..150 °C); unit 0.01 °C. */
#define THERMO_TEMP_INVALID (-32768)

/**
 * @brief Configure the thermistor ADC and start the 200 ms sampling task.
 * @return ESP_OK on success; a driver error if ADC setup fails.
 */
esp_err_t thermo_init(void);

/**
 * @brief Read the latest sample.
 * @param raw Output: ADC raw value 0..4095, may be NULL.
 * @param millivolt Output: millivolts across the thermistor, may be NULL.
 * @param temp_c_x100 Output: temperature in 0.01 °C (2530 = 25.30 °C);
 *        THERMO_TEMP_INVALID before the first sample or when out of range.
 *        May be NULL.
 * @note Returns cached values only; never triggers a conversion, never blocks.
 */
void thermo_get(int *raw, int *millivolt, int *temp_c_x100);

/**
 * @brief Whether at least one sample has completed successfully.
 * @return true once a valid sample exists.
 */
bool thermo_ready(void);

#ifdef __cplusplus
}
#endif
