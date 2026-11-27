/* Includes ------------------------------------------------------------------ */

#include "key.h"

#include <stdbool.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

/* Defines ------------------------------------------------------------------- */

#define KEY_POLL_MS     10
#define KEY_DEBOUNCE_MS 20
#define KEY_REPEAT_MS   500
#define KEY_HOLD_MS     500
#define KEY_QUEUE_LEN   16

/* Types --------------------------------------------------------------------- */

typedef enum {
    ST_RELEASED = 0,
    ST_PRESS_DEBOUNCE,
    ST_PRESSED,
    ST_RELEASE_DEBOUNCE,
} key_state_e;

typedef struct {
    key_id_e id;
    gpio_num_t pin;
    int pressed_level;
    key_state_e state;
    TickType_t ref_tick;
    TickType_t hold_ref;
    TickType_t repeat_tick;
    bool has_press;
    uint16_t repeat_count;
    uint16_t hold_ms;
} key_slot_t;

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "key";

static key_slot_t s_keys[KEY_NUM] = {
    {.id = KEY_0, .pin = GPIO_NUM_46, .pressed_level = 0},
    {.id = KEY_1, .pin = GPIO_NUM_45, .pressed_level = 0},
};

static QueueHandle_t s_queue;

/* Private ------------------------------------------------------------------- */

static bool elapsed(TickType_t start, uint32_t ms, TickType_t now)
{
    return (TickType_t)(now - start) >= pdMS_TO_TICKS(ms);
}

static bool is_down(const key_slot_t *key)
{
    return gpio_get_level(key->pin) == key->pressed_level;
}

static void emit(const key_slot_t *key, key_action_e action, uint16_t extra)
{
    key_event_t event = {
        .id = key->id,
        .action = action,
        .extra = extra,
    };
    ESP_LOGI(TAG, "id=%d action=%d extra=%u", (int)key->id, (int)action, (unsigned)extra);
    if (!s_queue || xQueueSend(s_queue, &event, 0) != pdTRUE) {
        ESP_LOGW(TAG, "queue full, drop id=%d action=%d", (int)key->id, (int)action);
    }
}

static void poll_key(key_slot_t *key, TickType_t now)
{
    bool down = is_down(key);

    switch (key->state) {
    case ST_RELEASED:
        if (down) {
            key->state = ST_PRESS_DEBOUNCE;
            key->ref_tick = now;
        }
        break;

    case ST_PRESS_DEBOUNCE:
        if (!down) {
            key->state = ST_RELEASED;
            break;
        }
        if (!elapsed(key->ref_tick, KEY_DEBOUNCE_MS, now)) {
            break;
        }
        if (key->has_press && !elapsed(key->repeat_tick, KEY_REPEAT_MS, now)) {
            key->repeat_count++;
        } else {
            key->repeat_count = 1;
        }
        key->has_press = true;
        key->repeat_tick = now;
        key->hold_ref = now;
        key->hold_ms = 0;
        key->state = ST_PRESSED;
        emit(key, key->repeat_count == 1 ? KEY_ACTION_PRESS : KEY_ACTION_REPEATED_PRESS, key->repeat_count);
        break;

    case ST_PRESSED:
        if (!down) {
            key->state = ST_RELEASE_DEBOUNCE;
            key->ref_tick = now;
            break;
        }
        if (elapsed(key->hold_ref, KEY_HOLD_MS, now)) {
            key->hold_ms += KEY_HOLD_MS;
            key->hold_ref = now;
            emit(key, KEY_ACTION_HOLDING, key->hold_ms);
        }
        break;

    case ST_RELEASE_DEBOUNCE:
        if (down) {
            key->state = ST_PRESSED;
            break;
        }
        if (!elapsed(key->ref_tick, KEY_DEBOUNCE_MS, now)) {
            break;
        }
        key->state = ST_RELEASED;
        if (key->repeat_count == 1 && key->hold_ms == 0) {
            emit(key, KEY_ACTION_RELEASED, 0);
        } else if (key->hold_ms > 0) {
            emit(key, KEY_ACTION_HOLD_RELEASED, key->hold_ms);
        } else {
            emit(key, KEY_ACTION_REPEATED_RELEASED, key->repeat_count);
        }
        break;
    }
}

static void key_task(void *arg)
{
    (void)arg;
    while (1) {
        TickType_t now = xTaskGetTickCount();
        for (int i = 0; i < KEY_NUM; i++) {
            poll_key(&s_keys[i], now);
        }
        vTaskDelay(pdMS_TO_TICKS(KEY_POLL_MS));
    }
}

/* Public -------------------------------------------------------------------- */

esp_err_t key_init(void)
{
    uint64_t mask = 0;
    for (int i = 0; i < KEY_NUM; i++) {
        mask |= 1ULL << s_keys[i].pin;
    }
    gpio_config_t conf = {
        .pin_bit_mask = mask,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&conf), TAG, "gpio");
    s_queue = xQueueCreate(KEY_QUEUE_LEN, sizeof(key_event_t));
    if (!s_queue) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(key_task, "key", 3072, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "KEY0 GPIO46, KEY1 GPIO45, active low");
    return ESP_OK;
}

esp_err_t key_receive(key_event_t *event, uint32_t timeout_ms)
{
    if (!event) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_queue) {
        return ESP_ERR_INVALID_STATE;
    }
    TickType_t ticks = (timeout_ms == 0) ? 0 : pdMS_TO_TICKS(timeout_ms);
    if (xQueueReceive(s_queue, event, ticks) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}
