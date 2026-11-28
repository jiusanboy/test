/*
 * CDC 控制协议(帧层):帧编解码、命令分发、主动上报、"boot" 烧录监听。
 * 帧格式见 cdc_protocol.h 与 docs/protocol.md,寄存器表见 regs.h。
 */

/* Includes ------------------------------------------------------------------ */
#include "cdc_protocol.h"

#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pc_host_cdc.h"
#include "regs.h"
#include "soc/lp_system_reg.h"
#include "soc/soc.h"

/* Defines ------------------------------------------------------------------- */

#define CDC_ACC_N   (CDC_PROTO_HEADER_LEN + CDC_PROTO_MAX_PAYLOAD + CDC_PROTO_CRC_LEN)

/* 本固件回复帧的最大 payload */
#define CDC_REPLY_MAX_PAYLOAD   64u

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "cdc_proto";

/* "boot" 监听:最近 4 字节的滑动窗口 */
static uint32_t s_boot_sh;

/* 收帧累积缓冲:feed 逐字节喂,parse_acc 切出完整帧后搬走。 */
static uint8_t s_acc[CDC_ACC_N];
static size_t s_acc_n;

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
    /* 上位机自己的 SET 只回应答,不发 EVENT 回声;本地改动由 UI 调 protocol_cdc_send。 */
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

/*
 * 一键烧录:CDC 收到 ASCII 字符串 "boot" 即进 ROM 下载模式。
 * 置 LP_SYSTEM_REG_FORCE_DOWNLOAD_BOOT 后复位,ROM 启动时无视 BOOT 脚,
 * 直接进 USB-OTG 下载模式,同一 Type-C 口重新枚举成 303A:0012,
 * 之后用 VSCode/官方烧录工具对该口烧录即可,烧完断电重启。
 *
 * 现有协议帧(寄存器读写)的 payload 都是小数值(曝光 ≤200000、增益 ≤155、
 * 亮度 ≤100),不可能连续出现 'b''o''o''t' 这四个字节,不会误触发。
 */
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

/* CDC 任务每喂来一字节:先看烧录串,再进收帧缓冲尝试切帧。 */
static void feed(uint8_t ch)
{
    boot_watch(ch);
    if (s_acc_n < sizeof(s_acc)) {
        s_acc[s_acc_n++] = ch;
    }
    parse_acc(s_acc, &s_acc_n);
}

/* Public -------------------------------------------------------------------- */

void protocol_cdc_init(void)
{
    pc_host_cdc_register(feed);
}

void protocol_cdc_send(protocol_cdc_msg_e msg, uint16_t addr, uint32_t value)
{
    uint8_t body[3 + 4];

    switch (msg) {
    case PROTOCOL_CDC_MSG_EVENT:
        send_frame(CDC_FUNC_EVENT, body, pack_regs(body, addr, 1, &value));
        break;
    default:
        ESP_LOGW(TAG, "send: unknown msg %d", (int)msg);
        break;
    }
}
