/* Includes ------------------------------------------------------------------ */

#include "pc_host_bulk.h"

#include <string.h>

#include "camera.h"
#include "device/usbd_pvt.h"
#include "esp_cache.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tusb.h"

/* Defines ------------------------------------------------------------------- */

/* 一帧约 6.3 MB，发送本身大约 146 ms。6.5 fps 的间隔是 1000000/6.5 ≈ 153846 us。 */
#define RAW_STREAM_INTERVAL_US  153846u
#define RAW_HDR_MAGIC   "RAW10"
#define RAW_EP_IN       0x83
/* 原装 TinyUSB 的 usbd_edpt_xfer() 长度是 uint16，最大 65535。
 * 中间每一笔必须是 512 的整数倍，否则短包会让 WinUSB 提前结束这一帧。
 * 127×512 = 65024。最后一笔可以不满，用来结束整帧。 */
#define RAW_USB_CHUNK   (127u * 512u)

/* Types --------------------------------------------------------------------- */

typedef struct __attribute__((packed)) {
    char magic[8];
    uint16_t w;
    uint16_t h;
    uint16_t stride;
    uint16_t flags;
    uint32_t bytes;
    uint32_t seq;
    uint32_t t_ms;
    uint32_t reserved;
} raw10_hdr_t;

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "pc_host_bulk";

static SemaphoreHandle_t s_tx_done;
static uint8_t s_hdr[64] __attribute__((aligned(64)));
static volatile bool s_stream_on;
static volatile uint32_t s_seq;

/* Hardware ------------------------------------------------------------------ */

void tud_vendor_tx_cb(uint8_t itf, uint32_t sent_bytes)
{
    (void)itf;
    (void)sent_bytes;
    if (s_tx_done) {
        xSemaphoreGive(s_tx_done);
    }
}

/* Private ------------------------------------------------------------------- */

static void cache_clean(void *p, size_t n)
{
    size_t sz = (n + 63u) & ~63u;
    esp_cache_msync(p, sz, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
}

static void tx_drain(void)
{
    if (!s_tx_done) {
        return;
    }
    while (xSemaphoreTake(s_tx_done, 0) == pdTRUE) {
    }
}

/* 图像直接从 PSRAM 交给 USB DMA。32 字节头在内部 SRAM，不走整帧拷贝。 */
static size_t usb_send(const void *data, size_t len)
{
    const uint8_t *src = (const uint8_t *)data;
    const int64_t t0 = esp_timer_get_time();
    size_t off = 0;

    if (!data || len == 0 || !s_tx_done || !tud_vendor_mounted() || !tud_ready()) {
        return 0;
    }
    tx_drain();
    while (off < len) {
        uint32_t n = (uint32_t)((len - off) > RAW_USB_CHUNK ? RAW_USB_CHUNK : (len - off));

        if (!s_stream_on || (esp_timer_get_time() - t0) > 3000000) {
            return off;
        }
        cache_clean((void *)(src + off), n);
        if (!usbd_edpt_xfer(0, RAW_EP_IN, (uint8_t *)(src + off), (uint16_t)n)) {
            /* 上一笔 DMA 还没结束就返回，调用方会放开帧缓冲再塞下一帧头，主机就错位。 */
            if (!usbd_edpt_busy(0, RAW_EP_IN)) {
                return off;
            }
            if (xSemaphoreTake(s_tx_done, pdMS_TO_TICKS(2000)) != pdTRUE) {
                return off;
            }
            if (!usbd_edpt_xfer(0, RAW_EP_IN, (uint8_t *)(src + off), (uint16_t)n)) {
                return off;
            }
        }
        if (xSemaphoreTake(s_tx_done, pdMS_TO_TICKS(500)) != pdTRUE) {
            /* 500 ms 只是快路径。端点仍忙就继续等这笔发完，不要中途换帧。 */
            if (!usbd_edpt_busy(0, RAW_EP_IN)) {
                return off;
            }
            if (xSemaphoreTake(s_tx_done, pdMS_TO_TICKS(2500)) != pdTRUE) {
                return off;
            }
        }
        off += n;
    }
    return len;
}

static void bulk_task(void *arg)
{
    const uint16_t stride = (uint16_t)(CAM_FRAME_W * CAM_RAW10_BPP / 8);
    uint32_t last_us = 0;

    (void)arg;
    ESP_LOGI(TAG, "RAW10 bulk armed, 6.5 fps, interval %u us, psram chunk %u",
             (unsigned)RAW_STREAM_INTERVAL_US, (unsigned)RAW_USB_CHUNK);
    while (1) {
        int64_t now_us = esp_timer_get_time();

        /* WinUSB 还没认领 IN 端点时不要塞 6.3 MB，否则 Windows 会复位总线。 */
        if (!s_stream_on || !tud_mounted() || !tud_vendor_mounted()) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        uint32_t now_tick = (uint32_t)now_us;
        if (last_us && (now_tick - last_us) < RAW_STREAM_INTERVAL_US) {
            vTaskDelay(1);
            continue;
        }

        const void *payload = NULL;
        size_t n = 0;
        uint32_t csi_frame = 0;
        if (!cam_hold_raw10(&payload, &n, &csi_frame) || n == 0) {
            vTaskDelay(1);
            continue;
        }
        cam_raw10_sync(payload, 0, n);
        last_us = now_tick;

        raw10_hdr_t hdr = {0};
        memcpy(hdr.magic, RAW_HDR_MAGIC, 5);
        hdr.w = CAM_FRAME_W;
        hdr.h = CAM_FRAME_H;
        hdr.stride = stride;
        hdr.flags = 1;
        hdr.bytes = (uint32_t)n;
        hdr.seq = csi_frame;
        hdr.t_ms = (uint32_t)(now_us / 1000);
        hdr.reserved = ++s_seq;
        memcpy(s_hdr, &hdr, sizeof(hdr));

        size_t hs = usb_send(s_hdr, sizeof(hdr));
        size_t ps = usb_send(payload, n);
        cam_unhold_raw10();
        if (hs != sizeof(hdr) || ps != n) {
            ESP_LOGW(TAG, "RAW xfer short hdr=%u/%u payload=%u/%u",
                     (unsigned)hs, (unsigned)sizeof(hdr), (unsigned)ps, (unsigned)n);
        }
    }
}

/* Public -------------------------------------------------------------------- */

void pc_host_bulk_sw(bool on)
{
    s_stream_on = on;
    ESP_LOGI(TAG, "RAW bulk stream %s", on ? "ON" : "OFF");
}

bool pc_host_bulk_is_on(void)
{
    return s_stream_on;
}

esp_err_t pc_host_bulk_start_task(void)
{
    s_tx_done = xSemaphoreCreateBinary();
    if (!s_tx_done) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(bulk_task, "pc_bulk", 6144, NULL, 8, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
