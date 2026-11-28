/* Includes ------------------------------------------------------------------ */

#include "pc_host_cdc.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tusb.h"

/*
 * CDC 字节流(传输层):TinyUSB 回调收进环形缓冲,CDC 任务逐字节调上层 rx 回调;
 * 上层经 pc_host_cdc_write 回帧。帧语义不在这层。无数据时不回调(同普通串口)。
 */

/* Defines ------------------------------------------------------------------- */

#define CDC_RX_N    1024

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "pc_host_cdc";

static uint8_t s_rx[CDC_RX_N];
static volatile uint32_t s_w;
static volatile uint32_t s_r;
static SemaphoreHandle_t s_rx_sem;
static pc_host_cdc_rx_fn s_rx_fn;

/* Hardware ------------------------------------------------------------------ */

void tud_cdc_rx_cb(uint8_t itf)
{
    (void)itf;
    uint8_t buf[64];
    while (tud_cdc_available()) {
        uint32_t n = tud_cdc_read(buf, sizeof(buf));
        if (n == 0) {
            break;
        }
        for (uint32_t i = 0; i < n; i++) {
            uint32_t nxt = (s_w + 1u) % CDC_RX_N;
            if (nxt == s_r) {
                break;
            }
            s_rx[s_w] = buf[i];
            s_w = nxt;
        }
    }
    if (s_rx_sem) {
        xSemaphoreGive(s_rx_sem);
    }
}

/* Private ------------------------------------------------------------------- */

static int cdc_getchar(void)
{
    if (s_r == s_w) {
        return -1;
    }
    int ch = (int)s_rx[s_r];
    s_r = (s_r + 1u) % CDC_RX_N;
    return ch;
}

/* 有数据才唤醒;拼帧、I2C、NVS 这些重活都经 rx 回调在这个任务里做,
 * 不进 TinyUSB 栈任务。无数据时阻塞等待,不回调上层。 */
static void cdc_task(void *arg)
{
    int ch;

    (void)arg;
    while (!s_rx_fn) {
        /* 协议层还没注册,字节留在缓冲里等 */
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    while (1) {
        (void)xSemaphoreTake(s_rx_sem, portMAX_DELAY);
        while ((ch = cdc_getchar()) >= 0) {
            s_rx_fn((uint8_t)ch);
        }
    }
}

/* Public -------------------------------------------------------------------- */

size_t pc_host_cdc_write(const void *data, size_t n)
{
    if (!data || n == 0 || !tud_ready()) {
        return 0;
    }
    const uint8_t *p = (const uint8_t *)data;
    size_t off = 0;
    int64_t t0 = esp_timer_get_time();
    while (off < n) {
        /* 上位机拆一帧 RAW10 时读 CDC 会停一下,回复要多等,不能 20 ms 就丢掉。 */
        if (esp_timer_get_time() - t0 > 800000) {
            break;
        }
        if (!tud_ready()) {
            break;
        }
        uint32_t avail = tud_cdc_write_available();
        if (avail == 0) {
            tud_cdc_write_flush();
            vTaskDelay(1);
            continue;
        }
        size_t chunk = n - off;
        if (chunk > avail) {
            chunk = avail;
        }
        tud_cdc_write(p + off, chunk);
        off += chunk;
        if (tud_cdc_write_available() == 0) {
            tud_cdc_write_flush();
        }
    }
    tud_cdc_write_flush();
    if (off < n) {
        ESP_LOGW(TAG, "cdc write short %u/%u", (unsigned)off, (unsigned)n);
    }
    return off;
}

void pc_host_cdc_register(pc_host_cdc_rx_fn rx)
{
    s_rx_fn = rx;
}

esp_err_t pc_host_cdc_start_task(void)
{
    s_rx_sem = xSemaphoreCreateBinary();
    if (!s_rx_sem) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(cdc_task, "pc_cdc", 6144, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
