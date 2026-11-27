#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Register addresses of the control protocol. Values travel on the wire as
 * little-endian u32; semantics per address below. The high byte of the
 * address is the group number; new registers go into their group.
 */
typedef enum {
    /* 0x00xx camera */
    REG_EXPOSURE_US = 0x0001,  /* RW exposure, us. 1 .. cam_get_max_exp_us() */
    REG_GAIN_X10 = 0x0002,     /* RW gain, 0.1x. STORAGE_GAIN_X10_MIN..MAX */
    REG_FRAME_US = 0x0008,     /* RO current frame duration, us */
    REG_FRAMES = 0x0009,       /* RO cumulative CSI frames */
    REG_CSI_ERR = 0x000A,      /* RO cumulative CSI errors */
    /* 0x10xx light */
    REG_LED_PERCENT = 0x1001,  /* RW brightness, 0..STORAGE_LED_PERCENT_MAX */
    /* 0x20xx link */
    REG_PREVIEW_ON = 0x2001,   /* RW Bulk preview switch, 0/1 */
    REG_USB_SENT = 0x2008,     /* RO Bulk frames sent */
    REG_USB_SKIP = 0x2009,     /* RO Bulk frames skipped */
    /* 0x30xx sensor */
    REG_TEMP_C_X100 = 0x3001,  /* RO liquid temperature, i32, 0.01 °C; THERMO_TEMP_INVALID when invalid */
} reg_addr_e;

/* Maximum number of registers in one GET/SET. */
#define REGS_BATCH_MAX    8u

/**
 * @brief Read count consecutive registers starting at addr.
 * @param addr Start address.
 * @param count Count, 1..REGS_BATCH_MAX.
 * @param values Output array with at least count elements, must not be NULL.
 * @return ESP_OK on success; ESP_ERR_NOT_FOUND if any address does not exist;
 *         ESP_ERR_INVALID_ARG on bad arguments.
 */
esp_err_t regs_read(uint16_t addr, uint8_t count, uint32_t *values);

/**
 * @brief Write count consecutive registers starting at addr.
 * @param addr Start address.
 * @param count Count, 1..REGS_BATCH_MAX.
 * @param values Values to write, must not be NULL.
 * @return ESP_OK on success; ESP_ERR_NOT_FOUND address does not exist;
 *         ESP_ERR_NOT_SUPPORTED address is read-only;
 *         ESP_ERR_INVALID_ARG value out of range or bad arguments;
 *         otherwise a hardware error.
 * @note The whole batch is validated (exists, writable, in range) before
 *       anything is applied. If a hardware write then fails, earlier items
 *       are already in effect and the first error is returned.
 */
esp_err_t regs_write(uint16_t addr, uint8_t count, const uint32_t *values);

#ifdef __cplusplus
}
#endif
