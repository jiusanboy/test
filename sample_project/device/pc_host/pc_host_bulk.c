/* Includes ------------------------------------------------------------------ */

#include "pc_host_int.h"

#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_cache.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "tusb.h"
#include "device/usbd_pvt.h"
#include "camera.h"
#include "freertos/idf_additions.h"

/* Defines ------------------------------------------------------------------- */

/* 一帧约 6.3 MB，发送本身大约 146 ms。6.5 fps 的间隔是 1000000/6.5 ≈ 153846 us。 */
#define RAW_STREAM_INTERVAL_US  153846u
#define RAW_HDR_MAGIC   "RAW10"
#define RAW_EP_IN       0x83
/* DIEPTSIZ 最多 1023 个包、524287 字节。1023×512 是按包对齐的最大一笔。 */
#define RAW_USB_CHUNK   (1023u * 512u)
#define STAT_PERIOD_US  1000000LL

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
static volatile uint32_t s_sent_n;
static volatile uint32_t s_usb_skip;
static volatile uint32_t s_last_csi_frame;
static int64_t s_stat_us;
static uint32_t s_cpu_t0;
static uint32_t s_idle0;
static uint32_t s_idle1;
static uint32_t s_last_frame_ms;

/* Public -------------------------------------------------------------------- */

void pc_host_bulk_set_preview(bool on)
{
    s_stream_on = on;
    ESP_LOGI(TAG, "RAW bulk stream %s", on ? "ON" : "OFF");
}

bool pc_host_bulk_preview_on(void)
{
    return s_stream_on;
}

void pc_host_bulk_stat(uint32_t *sent_n, uint32_t *skip_n)
{
    if (sent_n) {
        *sent_n = s_sent_n;
    }
    if (skip_n) {
        *skip_n = s_usb_skip;
    }
}

void tud_vendor_tx_cb(uint8_t itf, uint32_t sent_bytes)
{
    (void)itf;
    (void)sent_bytes;
    if (s_tx_done) {
        xSemaphoreGive(s_tx_done);
    }
}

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

static void cpu_mark(void)
{
    s_cpu_t0 = (uint32_t)esp_timer_get_time();
    s_idle0 = ulTaskGetIdleRunTimeCounterForCore(0);
    s_idle1 = ulTaskGetIdleRunTimeCounterForCore(1);
}

/* 空闲时间占这段墙钟的比例。返回值是这个核的忙碌百分比。 */
static int core_busy(uint32_t dt, uint32_t idle_now, uint32_t idle_then)
{
    uint32_t idle = idle_now - idle_then;

    if (dt == 0 || idle >= dt) {
        return 0;
    }
    return (int)(100 - (uint64_t)idle * 100 / dt);
}

static void psram_usage(uint32_t *used_kb, uint32_t *total_kb, unsigned *pct)
{
    size_t total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    size_t free_sz = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t used = total > free_sz ? total - free_sz : 0;

    *used_kb = (uint32_t)(used / 1024u);
    *total_kb = (uint32_t)(total / 1024u);
    *pct = total == 0 ? 0u : (unsigned)((uint64_t)used * 100u / total);
}

static void log_usage(bool with_frame)
{
    uint32_t now = (uint32_t)esp_timer_get_time();
    uint32_t dt = now - s_cpu_t0;
    int cpu0 = core_busy(dt, ulTaskGetIdleRunTimeCounterForCore(0), s_idle0);
    int cpu1 = core_busy(dt, ulTaskGetIdleRunTimeCounterForCore(1), s_idle1);
    uint32_t used_kb = 0;
    uint32_t total_kb = 0;
    unsigned pct = 0;

    psram_usage(&used_kb, &total_kb, &pct);
    if (with_frame) {
        ESP_LOGI(TAG, "frame %u ms sent=%lu cpu0=%d cpu1=%d cpu=%d psram=%u/%u KB %u%%",
                 (unsigned)s_last_frame_ms, (unsigned long)s_sent_n,
                 cpu0, cpu1, (cpu0 + cpu1) / 2,
                 (unsigned)used_kb, (unsigned)total_kb, pct);
    } else {
        ESP_LOGI(TAG, "cpu0=%d cpu1=%d cpu=%d psram=%u/%u KB %u%%",
                 cpu0, cpu1, (cpu0 + cpu1) / 2,
                 (unsigned)used_kb, (unsigned)total_kb, pct);
    }
    cpu_mark();
    s_stat_us = esp_timer_get_time();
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
        if (!usbd_edpt_xfer(0, RAW_EP_IN, (uint8_t *)(src + off), n)) {
            return off;
        }
        if (xSemaphoreTake(s_tx_done, pdMS_TO_TICKS(500)) != pdTRUE) {
            return off;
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
    cpu_mark();
    s_stat_us = esp_timer_get_time();
    ESP_LOGI(TAG, "RAW10 bulk armed, 6.5 fps, interval %u us, psram chunk %u",
             (unsigned)RAW_STREAM_INTERVAL_US, (unsigned)RAW_USB_CHUNK);
    while (1) {
        int64_t now_us = esp_timer_get_time();

        if (now_us - s_stat_us >= STAT_PERIOD_US) {
            log_usage(false);
        }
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
        if (s_last_csi_frame != 0 && csi_frame > s_last_csi_frame + 1) {
            s_usb_skip += csi_frame - s_last_csi_frame - 1;
        }
        s_last_csi_frame = csi_frame;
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

        int64_t t0 = esp_timer_get_time();
        size_t hs = usb_send(s_hdr, sizeof(hdr));
        size_t ps = usb_send(payload, n);
        cam_unhold_raw10();
        if (hs == sizeof(hdr) && ps == n) {
            s_last_frame_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
            s_sent_n++;
            log_usage(true);
        } else {
            ESP_LOGW(TAG, "RAW xfer short hdr=%u/%u payload=%u/%u",
                     (unsigned)hs, (unsigned)sizeof(hdr), (unsigned)ps, (unsigned)n);
        }
    }
}

esp_err_t pc_host_bulk_start(void)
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
