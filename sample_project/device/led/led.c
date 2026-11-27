/* Includes ------------------------------------------------------------------ */

#include "led.h"

#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_log.h"

/* Defines ------------------------------------------------------------------- */

#define LED_GPIO        26
#define LED_FREQ_HZ     5000
#define LED_DUTY_BITS   LEDC_TIMER_10_BIT
#define LED_DUTY_MAX    (1u << 10)

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "led";

static uint8_t s_percent;

/* Public -------------------------------------------------------------------- */

esp_err_t led_init(void)
{
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LED_DUTY_BITS,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = LED_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t channel = {
        .gpio_num = LED_GPIO,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
        .sleep_mode = LEDC_SLEEP_MODE_NO_ALIVE_NO_PD,
    };

    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "timer");
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel), TAG, "channel");
    ESP_RETURN_ON_ERROR(ledc_fade_func_install(0), TAG, "fade");
    s_percent = 0;
    ESP_LOGI(TAG, "gpio%d pwm %u Hz, brightness 0%%", LED_GPIO, LED_FREQ_HZ);
    return ESP_OK;
}

esp_err_t led_set_percent(uint8_t percent)
{
    uint32_t duty;

    if (percent > 100) {
        percent = 100;
    }
    duty = (uint32_t)percent * LED_DUTY_MAX / 100u;
    ESP_RETURN_ON_ERROR(ledc_set_duty_and_update(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty, 0),
                        TAG, "duty");
    if (percent != s_percent) {
        ESP_LOGI(TAG, "brightness %u%%", percent);
    }
    s_percent = percent;
    return ESP_OK;
}

uint8_t led_get_percent(void)
{
    return s_percent;
}
