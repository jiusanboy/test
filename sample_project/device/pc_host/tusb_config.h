#pragma once

#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#if CONFIG_IDF_TARGET_ESP32P4
#   define CFG_TUSB_RHPORT1_MODE    (OPT_MODE_DEVICE | OPT_MODE_HIGH_SPEED)
#   define CONFIG_USB_HS            1
#else
#   define CFG_TUSB_RHPORT0_MODE    (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)
#   define CONFIG_USB_HS            0
#endif

#ifndef CFG_TUSB_MCU
#error CFG_TUSB_MCU must be defined
#endif

#ifndef ESP_PLATFORM
#define ESP_PLATFORM 1
#endif

#ifndef CFG_TUSB_OS
#define CFG_TUSB_OS           OPT_OS_FREERTOS
#endif

#if TU_CHECK_MCU(OPT_MCU_ESP32S2, OPT_MCU_ESP32S3, OPT_MCU_ESP32P4, OPT_MCU_ESP32S31, OPT_MCU_ESP32H4)
#define CFG_TUSB_OS_INC_PATH    freertos/
#endif

#ifndef CFG_TUSB_DEBUG
#define CFG_TUSB_DEBUG        0
#endif

#define CFG_TUD_ENABLED       1

#ifndef CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_SECTION
#endif

#ifndef CFG_TUSB_MEM_ALIGN
#define CFG_TUSB_MEM_ALIGN        __attribute__((aligned(64)))
#endif

/* P4 高速口默认是从机模式：CPU 在中断里逐个 512 字节包填 FIFO，实测大约 7 MB/s。
 * 打开 DMA 后由控制器按 16 KB 从内存取数。 */
#define CFG_TUD_DWC2_DMA_ENABLE   1
/* GAHBCFG.HBSTLEN：2=INCR4（16 字节），3=INCR8（32 字节），4=INCR16（64 字节）。
 * 图像 DMA 用 INCR16。复位时写入，运行中不能改。 */
#define CFG_TUD_DWC2_HBSTLEN      4

#ifndef CFG_TUD_ENDPOINT0_SIZE
#define CFG_TUD_ENDPOINT0_SIZE    64
#endif

#define CFG_TUD_CDC              1
#define CFG_TUD_CDC_RX_BUFSIZE   512
#define CFG_TUD_CDC_TX_BUFSIZE   512
#define CFG_TUD_CDC_EP_BUFSIZE   512

#define CFG_TUD_VENDOR           1
/* 图像不走这个软件 FIFO。FIFO 被抽空时 TinyUSB 会补一个零长度包，
 * Windows 读 1 MB 会被提前结束，日志里就是「读到 16384」。 */
#define CFG_TUD_VENDOR_EPSIZE      512
#define CFG_TUD_VENDOR_RX_BUFSIZE  64
#define CFG_TUD_VENDOR_TX_BUFSIZE  0

#define CFG_TUD_VIDEO            0
#define CFG_TUD_VIDEO_STREAMING  0

#ifdef __cplusplus
}
#endif
