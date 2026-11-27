#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Active low, internal pull-up. */
typedef enum {
    KEY_0 = 0,
    KEY_1,
    KEY_NUM,
} key_id_e;

/* extra: repeat count, or milliseconds held for the hold actions. */
typedef enum {
    KEY_ACTION_PRESS = 0,
    KEY_ACTION_RELEASED,
    KEY_ACTION_REPEATED_PRESS,
    KEY_ACTION_REPEATED_RELEASED,
    KEY_ACTION_HOLDING,
    KEY_ACTION_HOLD_RELEASED,
} key_action_e;

typedef struct {
    key_id_e id;
    key_action_e action;
    uint16_t extra;
} key_event_t;

/**
 * @brief Configure the key GPIOs and start the 10 ms scan task.
 * @return ESP_OK on success; a driver error if GPIO setup fails;
 *         ESP_ERR_NO_MEM on resource shortage.
 * @note The task only debounces and queues events; fetch them with key_receive().
 */
esp_err_t key_init(void);

/**
 * @brief Take one key event from the queue.
 * @param event Output event, must not be NULL.
 * @param timeout_ms Wait time in milliseconds; 0 returns immediately.
 * @return ESP_OK if an event was taken; ESP_ERR_INVALID_ARG if event is NULL;
 *         ESP_ERR_INVALID_STATE before key_init(); ESP_ERR_TIMEOUT on timeout.
 * @note Blocks the calling task; do not call from an ISR.
 */
esp_err_t key_receive(key_event_t *event, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
