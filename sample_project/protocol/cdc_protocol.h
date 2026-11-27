/*
 * CDC binary frame protocol task. Frame format: docs/protocol.md.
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
    CDC_FUNC_EVENT = 0xFF,           /* device -> host, watched-register change report */
} cdc_func_e;

/* The first 2 payload bytes of every response are the result code: 0 ok, non-0 fail. */
typedef enum {
    CDC_OK = 0x0000,
    CDC_FAIL = 0x0001,
} cdc_err_e;

#define CDC_FW_MAJOR            1u
#define CDC_FW_MINOR            3u
#define CDC_FW_PATCH            0u

/**
 * @brief Start the CDC control-protocol task.
 * @return ESP_OK on success; ESP_ERR_NO_MEM if the task cannot be created.
 */
esp_err_t protocol_cdc_start(void);

#ifdef __cplusplus
}
#endif
