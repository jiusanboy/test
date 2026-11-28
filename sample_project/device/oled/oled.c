/* Includes ------------------------------------------------------------------ */

#include "oled.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_io_spi.h"
#include "esp_log.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

/* Defines ------------------------------------------------------------------- */

/* 原理图 SPI2：D0=GPIO8 D1=GPIO10 D2=GPIO11 D3=GPIO6 CLK=GPIO9 CS=GPIO7。
 * OLED_PWR_EN=GPIO53，高电平给屏上电。那一块图里没有复位脚，先不控 RST。
 * TE=GPIO12 由相机页用中断收。QSPI 时钟按手册写周期 20 ns 设成 50 MHz。 */
#define LCD_PWR_EN GPIO_NUM_53
#define LCD_PCLK_HZ (50 * 1000 * 1000)
#define LCD_CLK    GPIO_NUM_9
#define LCD_D0     GPIO_NUM_8
#define LCD_D1     GPIO_NUM_10
#define LCD_D2     GPIO_NUM_11
#define LCD_D3     GPIO_NUM_6
#define LCD_CS     GPIO_NUM_7
#define LCD_X_GAP 6

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "oled";

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;

/* Private ------------------------------------------------------------------- */

static esp_err_t oled_power_on(void)
{
    gpio_config_t conf = {
        .pin_bit_mask = 1ULL << LCD_PWR_EN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&conf), TAG, "pwr en");
    gpio_set_level(LCD_PWR_EN, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(LCD_PWR_EN, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_LOGI(TAG, "OLED_PWR_EN GPIO53 high");
    return ESP_OK;
}

/* Public -------------------------------------------------------------------- */

esp_lcd_panel_handle_t oled_get_panel(void)
{
    return s_panel;
}

esp_lcd_panel_io_handle_t oled_get_io(void)
{
    return s_io;
}

esp_err_t oled_set_format(oled_format_e fmt)
{
    if (!s_panel) {
        return ESP_ERR_INVALID_STATE;
    }
    if (fmt == OLED_FORMAT_GRAY256) {
        return esp_lcd_panel_co5300_set_gray256(s_panel, true);
    }
    if (fmt == OLED_FORMAT_RGB565) {
        return esp_lcd_panel_co5300_set_gray256(s_panel, false);
    }
    return ESP_ERR_INVALID_ARG;
}

esp_err_t oled_draw_bitmap(int x_start, int y_start, int x_end, int y_end,
                           const void *color_data)
{
    if (!s_panel) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_lcd_panel_draw_bitmap(s_panel, x_start, y_start, x_end, y_end, color_data);
}

esp_err_t oled_draw_end(void)
{
    if (!s_panel) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_lcd_panel_co5300_flush_wait(s_panel);
}

esp_err_t oled_init(void)
{
    ESP_RETURN_ON_ERROR(oled_power_on(), TAG, "power");

    const spi_bus_config_t buscfg = CO5300_PANEL_BUS_QSPI_CONFIG(
        LCD_CLK, LCD_D0, LCD_D1, LCD_D2, LCD_D3,
        OLED_H_RES * CONFIG_UI_DRAW_BUF_LINES * (int)sizeof(uint16_t));
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO), TAG, "spi bus");

    esp_lcd_panel_io_handle_t io = NULL;
    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = LCD_CS,
        .dc_gpio_num = -1,
        .spi_mode = 0,
        .pclk_hz = LCD_PCLK_HZ,
        .trans_queue_depth = 10,
        .lcd_cmd_bits = 32,
        .lcd_param_bits = 8,
        .flags = {
            .quad_mode = 1,
        },
    };
    ESP_RETURN_ON_ERROR(
        esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_cfg, &io),
        TAG, "panel io");

    co5300_vendor_config_t vendor_cfg = {
        .flags = {
            .use_qspi_interface = 1,
        },
    };
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = -1,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor_cfg,
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_co5300(io, &panel_cfg, &panel), TAG, "new panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "init");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(panel, LCD_X_GAP, 0), TAG, "gap");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "on");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_co5300_set_brightness(panel, 100), TAG, "brightness");

    s_io = io;
    s_panel = panel;
    ESP_LOGI(TAG, "CO5300 %dx%d QSPI on, pclk %u Hz", OLED_H_RES, OLED_V_RES, (unsigned)LCD_PCLK_HZ);
    return ESP_OK;
}
