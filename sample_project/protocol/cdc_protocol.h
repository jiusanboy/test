/*
 * CDC binary frame protocol. Frame format: docs/protocol.md.
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CDC_PROTO_MAGIC0        0xAAu
#define CDC_PROTO_MAGIC1        0x55u
#define CDC_PROTO_VERSION       0x01u
#define CDC_PROTO_HEADER_LEN    6u
#define CDC_PROTO_MAX_PAYLOAD   256u
#define CDC_PROTO_CRC_LEN       2u

/* Response function code = request function code | CDC_FUNC_RESPONSE_BIT. */
#define CDC_FUNC_RESPONSE_BIT   0x80u

typedef enum {
    CDC_FUNC_GET_REGS = 0x01,        /* host -> device, read registers */
    CDC_FUNC_SET_REGS = 0x02,        /* host -> device, write registers */
    CDC_FUNC_GET_DEVICE_INFO = 0x03, /* host -> device, protocol/firmware version, also serves as a ping */
    CDC_FUNC_EVENT = 0xFF,           /* device -> host, register change report */
} cdc_func_e;

/* The first 2 payload bytes of every response are the result code: 0 ok, non-0 fail. */
typedef enum {
    CDC_OK = 0x0000,
    CDC_FAIL = 0x0001,
} cdc_err_e;

/* Outbound message kinds for protocol_cdc_send(). Distinguished by parameter. */
typedef enum {
    PROTOCOL_CDC_MSG_EVENT, /* register change: addr + value -> EVENT frame */
} protocol_cdc_msg_e;

#define CDC_FW_MAJOR            1u
#define CDC_FW_MINOR            3u
#define CDC_FW_PATCH            0u

/**
 * @brief Register the RX handler with the CDC transport.
 * @note Call after pc_host_start() and after camera/LED parameters are restored.
 */
void protocol_cdc_init(void);

/**
 * @brief Send an outbound protocol message (one entry for all send kinds).
 * @param msg Message kind; currently only PROTOCOL_CDC_MSG_EVENT.
 * @param addr Register address (EVENT).
 * @param value New register value (EVENT).
 * @note Host SET does not use this path (SET gets a response only, no EVENT echo).
 *       Local UI changes call this after the hardware write succeeds.
 */
void protocol_cdc_send(protocol_cdc_msg_e msg, uint16_t addr, uint32_t value);

#ifdef __cplusplus
}
#endif
