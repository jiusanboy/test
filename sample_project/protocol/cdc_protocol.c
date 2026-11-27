/*
 * CDC 控制协议(帧层):帧编解码、命令分发、变化上报。
 * 帧格式见 cdc_protocol.h 与 docs/protocol.md,寄存器表见 regs.h。
 */

/* Includes ------------------------------------------------------------------ */
#include "cdc_protocol.h"

#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pc_host.h"
#include "regs.h"

/* Defines ------------------------------------------------------------------- */

#define CDC_ACC_N   (CDC_PROTO_HEADER_LEN + CDC_PROTO_MAX_PAYLOAD + CDC_PROTO_CRC_LEN)

/* 本固件回复帧的最大 payload */
#define CDC_REPLY_MAX_PAYLOAD   64u

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "cdc_proto";

/* 变化事件表:被监视的 RW 寄存器,本地(屏上)改动时立即上报,地址即事件标识。
 * 当前有屏上入口的是 LED_PERCENT(调光页 KEY0/KEY1);
 * EXPOSURE/GAIN/PREVIEW 尚无屏上入口,预留,将来屏上可调时自动生效。
 * 上位机自己 SET 的不上报(回读值同步进影子)。新增 RW 地址要加进这里。 */
static const uint16_t s_watch[] = {
    REG_EXPOSURE_US,
    REG_GAIN_X10,
    REG_LED_PERCENT,
    REG_PREVIEW_ON,
};
#define WATCH_COUNT   (sizeof(s_watch) / sizeof(s_watch[0]))

/* 各被盯寄存器最近一次已知的值。上位机自己 SET 的会同步进来,不产生回声事件。 */
static uint32_t s_watch_val[WATCH_COUNT];

/* Private ------------------------------------------------------------------- */

static uint16_t crc16_modbus(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;

    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 1u) {
                crc = (uint16_t)((crc >> 1) ^ 0xA001u);
            } else {
                crc >>= 1;
            }
        }
    }
    return crc;
}

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)((v >> 16) & 0xff);
    p[3] = (uint8_t)((v >> 24) & 0xff);
}

static uint16_t get_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void send_frame(uint8_t func, const uint8_t *payload, uint16_t len)
{
    uint8_t buf[CDC_PROTO_HEADER_LEN + CDC_REPLY_MAX_PAYLOAD + CDC_PROTO_CRC_LEN];
    uint16_t crc;

    if (len > CDC_REPLY_MAX_PAYLOAD) {
        ESP_LOGW(TAG, "reply too long: func=0x%02x len=%u, dropped", func, (unsigned)len);
        return;
    }
    buf[0] = CDC_PROTO_MAGIC0;
    buf[1] = CDC_PROTO_MAGIC1;
    buf[2] = CDC_PROTO_VERSION;
    buf[3] = func;
    put_u16(buf + 4, len);
    if (len > 0 && payload != NULL) {
        memcpy(buf + CDC_PROTO_HEADER_LEN, payload, len);
    }
    crc = crc16_modbus(buf, CDC_PROTO_HEADER_LEN + len);
    put_u16(buf + CDC_PROTO_HEADER_LEN + len, crc);
    (void)pc_host_cdc_write(buf, CDC_PROTO_HEADER_LEN + len + CDC_PROTO_CRC_LEN);
}

/* 应答:功能码加响应位,payload 首 2 字节恒为结果码。 */
static void reply_err(uint8_t func, uint16_t err)
{
    uint8_t body[2];

    put_u16(body, err);
    send_frame(func | CDC_FUNC_RESPONSE_BIT, body, sizeof(body));
}

/* 寄存器块装进 payload:addr u16 + count u8 + values u32*count。返回总长度。 */
static uint16_t pack_regs(uint8_t *body, uint16_t addr, uint8_t count, const uint32_t *values)
{
    put_u16(body, addr);
    body[2] = count;
    for (uint8_t i = 0; i < count; i++) {
        put_u32(body + 3 + i * 4u, values[i]);
    }
    return (uint16_t)(3u + (uint16_t)count * 4u);
}

/* 变化事件:自描述寄存器块,无应答、不重传。 */
static void send_change_event(uint16_t addr, uint32_t value)
{
    uint8_t body[3 + 4];

    send_frame(CDC_FUNC_EVENT, body, pack_regs(body, addr, 1, &value));
}

/* 上位机 SET 成功后同步影子(用回读值),不产生回声事件。 */
static void watch_note_written(uint16_t addr, uint8_t count, const uint32_t *values)
{
    for (uint8_t i = 0; i < count; i++) {
        for (size_t w = 0; w < WATCH_COUNT; w++) {
            if (s_watch[w] == (uint16_t)(addr + i)) {
                s_watch_val[w] = values[i];
            }
        }
    }
}

/* 启动时建立影子基线,不发事件;屏上本地改动在 watch_poll 里才会报。 */
static void watch_init(void)
{
    for (size_t w = 0; w < WATCH_COUNT; w++) {
        (void)regs_read(s_watch[w], 1, &s_watch_val[w]);
    }
}

/* 影子比对:谁变了就推谁的单寄存器事件。只在本任务里调用。 */
static void watch_poll(void)
{
    uint32_t value = 0;

    for (size_t w = 0; w < WATCH_COUNT; w++) {
        if (regs_read(s_watch[w], 1, &value) != ESP_OK) {
            continue;
        }
        if (value != s_watch_val[w]) {
            s_watch_val[w] = value;
            send_change_event(s_watch[w], value);
        }
    }
}

static void handle_get_regs(uint8_t func, const uint8_t *payload, uint16_t len)
{
    uint8_t body[2 + 1 + REGS_BATCH_MAX * 4];
    uint32_t values[REGS_BATCH_MAX];
    uint16_t addr;
    uint8_t count;
    esp_err_t err;

    if (len != 3) {
        ESP_LOGW(TAG, "get regs: bad len %u", len);
        reply_err(func, CDC_FAIL);
        return;
    }
    addr = get_u16(payload);
    count = payload[2];
    if (count == 0u || count > REGS_BATCH_MAX) {
        ESP_LOGW(TAG, "get regs: bad count %u", count);
        reply_err(func, CDC_FAIL);
        return;
    }
    err = regs_read(addr, count, values);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "get regs 0x%04x x%u failed: %s", addr, count, esp_err_to_name(err));
        reply_err(func, CDC_FAIL);
        return;
    }
    put_u16(body, CDC_OK);
    send_frame(func | CDC_FUNC_RESPONSE_BIT, body,
               (uint16_t)(2u + pack_regs(body + 2, addr, count, values)));
}

static void handle_set_regs(uint8_t func, const uint8_t *payload, uint16_t len)
{
    uint8_t body[2];
    uint32_t values[REGS_BATCH_MAX];
    uint16_t addr;
    uint8_t count;
    esp_err_t err;

    if (len < 3 || ((len - 3) % 4) != 0) {
        ESP_LOGW(TAG, "set regs: bad len %u", len);
        reply_err(func, CDC_FAIL);
        return;
    }
    addr = get_u16(payload);
    count = payload[2];
    if (count == 0u || count > REGS_BATCH_MAX || len != 3 + (uint16_t)count * 4u) {
        ESP_LOGW(TAG, "set regs: bad count %u len %u", count, len);
        reply_err(func, CDC_FAIL);
        return;
    }
    for (uint8_t i = 0; i < count; i++) {
        values[i] = get_u32(payload + 3 + i * 4u);
    }
    err = regs_write(addr, count, values);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "set regs 0x%04x x%u failed: %s", addr, count, esp_err_to_name(err));
        reply_err(func, CDC_FAIL);
        return;
    }
    /* 上位机自己的改动同步进影子,不再发变化事件。影子用回读值(曝光有量化,
     * 否则量化差会被当成屏上改动回声一个事件);回读失败就用写入值。 */
    if (regs_read(addr, count, values) != ESP_OK) {
        ESP_LOGW(TAG, "shadow sync readback 0x%04x x%u failed, use written", addr, count);
    }
    watch_note_written(addr, count, values);
    put_u16(body, CDC_OK);
    send_frame(func | CDC_FUNC_RESPONSE_BIT, body, 2);
}

static void handle_request(uint8_t func, const uint8_t *payload, uint16_t len)
{
    uint8_t body[8];

    switch (func) {
    case CDC_FUNC_GET_DEVICE_INFO:
        if (len != 0) {
            ESP_LOGW(TAG, "device info: bad len %u", len);
            reply_err(func, CDC_FAIL);
            return;
        }
        put_u16(body, CDC_OK);
        body[2] = CDC_PROTO_VERSION;
        body[3] = CDC_FW_MAJOR;
        body[4] = CDC_FW_MINOR;
        body[5] = CDC_FW_PATCH;
        send_frame(func | CDC_FUNC_RESPONSE_BIT, body, 6);
        return;

    case CDC_FUNC_GET_REGS:
        handle_get_regs(func, payload, len);
        return;

    case CDC_FUNC_SET_REGS:
        handle_set_regs(func, payload, len);
        return;

    default:
        ESP_LOGW(TAG, "unknown func 0x%02x", func);
        reply_err(func, CDC_FAIL);
        return;
    }
}

static void handle_frame(const uint8_t *frame, uint16_t len)
{
    uint8_t func = frame[3];

    if (frame[2] != CDC_PROTO_VERSION) {
        ESP_LOGW(TAG, "bad proto ver %u", frame[2]);
        reply_err(func, CDC_FAIL);
        return;
    }
    /* 应答和事件是给上位机的,设备收到直接忽略。 */
    if ((func & CDC_FUNC_RESPONSE_BIT) != 0u) {
        return;
    }
    handle_request(func, frame + CDC_PROTO_HEADER_LEN, len);
}

static void acc_drop(uint8_t *acc, size_t *n, size_t k)
{
    if (k >= *n) {
        *n = 0;
        return;
    }
    memmove(acc, acc + k, *n - k);
    *n -= k;
}

static void parse_acc(uint8_t *acc, size_t *n)
{
    while (*n > 0) {
        uint16_t len;
        uint16_t got;
        uint16_t cal;
        size_t total;

        if (acc[0] != CDC_PROTO_MAGIC0) {
            acc_drop(acc, n, 1);
            continue;
        }
        if (*n < 2) {
            return;
        }
        if (acc[1] != CDC_PROTO_MAGIC1) {
            acc_drop(acc, n, 1);
            continue;
        }
        if (*n < CDC_PROTO_HEADER_LEN) {
            return;
        }
        len = get_u16(acc + 4);
        if (len > CDC_PROTO_MAX_PAYLOAD) {
            acc_drop(acc, n, 1);
            continue;
        }
        total = CDC_PROTO_HEADER_LEN + len + CDC_PROTO_CRC_LEN;
        if (*n < total) {
            return;
        }
        cal = crc16_modbus(acc, CDC_PROTO_HEADER_LEN + len);
        got = get_u16(acc + CDC_PROTO_HEADER_LEN + len);
        if (got != cal) {
            acc_drop(acc, n, 1);
            continue;
        }
        handle_frame(acc, len);
        acc_drop(acc, n, total);
    }
}

static void cdc_task(void *arg)
{
    uint8_t acc[CDC_ACC_N];
    size_t acc_n = 0;
    int ch;

    (void)arg;
    watch_init();
    while (1) {
        int got = 0;

        while (acc_n < sizeof(acc) && (ch = pc_host_cdc_getchar()) >= 0) {
            acc[acc_n++] = (uint8_t)ch;
            got = 1;
        }
        if (acc_n > 0) {
            parse_acc(acc, &acc_n);
        }
        if (!got) {
            /* 空闲拍才盯变化:应答永远优先于上报。 */
            watch_poll();
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

/* Public -------------------------------------------------------------------- */

esp_err_t protocol_cdc_start(void)
{
    if (xTaskCreate(cdc_task, "pc_cdc", 6144, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
