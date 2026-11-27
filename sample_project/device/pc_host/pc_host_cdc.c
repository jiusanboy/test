/* Includes ------------------------------------------------------------------ */

#include "pc_host.h"

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/soc.h"
#include "soc/lp_system_reg.h"
#include "tusb.h"

/*
 * CDC 字节流(传输层):TinyUSB 回调收进环形缓冲,协议层 protocol/ 经
 * pc_host_cdc_getchar / pc_host_cdc_write 取字节、回帧。帧语义不在这层。
 */

/* Defines ------------------------------------------------------------------- */

#define CDC_RX_N    1024

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "pc_host_cdc";

static uint8_t s_rx[CDC_RX_N];
static volatile uint32_t s_w;
static volatile uint32_t s_r;

/* Hardware ------------------------------------------------------------------ */

/*
 * 一键烧录:CDC 收到 ASCII 字符串 "boot" 即进 ROM 下载模式。
 * 置 LP_SYSTEM_REG_FORCE_DOWNLOAD_BOOT 后复位,ROM 启动时无视 BOOT 脚,
 * 直接进 USB-OTG 下载模式,同一 Type-C 口重新枚举成 303A:0012,
 * 之后用 VSCode/官方烧录工具对该口烧录即可,烧完断电重启。
 *
 * 现有协议帧(寄存器读写)的 payload 都是小数值(曝光 ≤200000、增益 ≤155、
 * 亮度 ≤100),不可能连续出现 'b''o''o''t' 这四个字节,不会误触发。
 */
static uint32_t s_boot_sh; /* 最近 4 字节的滑动窗口 */

static void boot_watch(uint8_t ch)
{
    s_boot_sh = (s_boot_sh << 8) | ch;
    if (s_boot_sh == 0x626F6F74u) { /* "boot" */
        ESP_LOGW(TAG, "\"boot\" received: reboot into download mode");
        vTaskDelay(pdMS_TO_TICKS(20));
        REG_SET_BIT(LP_SYSTEM_REG_SYS_CTRL_REG, LP_SYSTEM_REG_FORCE_DOWNLOAD_BOOT);
        esp_restart();
    }
}

/* Private ------------------------------------------------------------------- */

static void cdc_rx_push(const uint8_t *data, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        uint32_t nxt = (s_w + 1u) % CDC_RX_N;
        boot_watch(data[i]);
        if (nxt == s_r) {
            break;
        }
        s_rx[s_w] = data[i];
        s_w = nxt;
    }
}

void tud_cdc_rx_cb(uint8_t itf)
{
    (void)itf;
    uint8_t buf[64];
    while (tud_cdc_available()) {
        uint32_t n = tud_cdc_read(buf, sizeof(buf));
        if (n == 0) {
            break;
        }
        cdc_rx_push(buf, n);
    }
}

/* Public -------------------------------------------------------------------- */

int pc_host_cdc_getchar(void)
{
    if (s_r == s_w) {
        return -1;
    }
    int ch = (int)s_rx[s_r];
    s_r = (s_r + 1u) % CDC_RX_N;
    return ch;
}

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
