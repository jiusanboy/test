/* Includes ------------------------------------------------------------------ */

#include "pc_host.h"

#include <string.h>
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_private/usb_phy.h"
#include "tusb.h"
#include "pc_host_int.h"

/* Defines ------------------------------------------------------------------- */

#define USB_VID  0x303A
#define USB_PID  0x40A7

enum {
    VENDOR_REQUEST_CAM = 1,
    VENDOR_REQUEST_MICROSOFT = 2
};

enum {
    ITF_NUM_CDC = 0,
    ITF_NUM_CDC_DATA,
    ITF_NUM_VENDOR,
    ITF_NUM_TOTAL
};

#define EPNUM_CDC_NOTIF   0x81
#define EPNUM_CDC_OUT     0x02
#define EPNUM_CDC_IN      0x82
#define EPNUM_VENDOR_IN   0x83

#define TUD_VENDOR_IN_ONLY_DESC_LEN  (9 + 7)
#define TUD_VENDOR_IN_ONLY_DESCRIPTOR(_itfnum, _stridx, _epin, _epsize) \
    9, TUSB_DESC_INTERFACE, _itfnum, 0, 1, TUSB_CLASS_VENDOR_SPECIFIC, 0xFF, 0x01, _stridx, \
    7, TUSB_DESC_ENDPOINT, _epin, TUSB_XFER_BULK, U16_TO_U8S_LE(_epsize), 0

#define CONFIG_TOTAL_LEN  (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_VENDOR_IN_ONLY_DESC_LEN)

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "pc_host";

static usb_phy_handle_t s_phy;

tusb_desc_device_t const desc_device = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,
    .bDeviceClass       = TUSB_CLASS_MISC,
    .bDeviceSubClass    = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol    = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = USB_VID,
    .idProduct          = USB_PID,
    .bcdDevice          = 0x0100,
    .iManufacturer      = 0x01,
    .iProduct           = 0x02,
    .iSerialNumber      = 0x03,
    .bNumConfigurations = 0x01
};

/* Hardware ------------------------------------------------------------------ */

uint8_t const *tud_descriptor_device_cb(void)
{
    return (uint8_t const *)&desc_device;
}

uint8_t const desc_fs_configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, 0x00, 250),
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC, 4, EPNUM_CDC_NOTIF, 8, EPNUM_CDC_OUT, EPNUM_CDC_IN, 64),
    TUD_VENDOR_IN_ONLY_DESCRIPTOR(ITF_NUM_VENDOR, 5, EPNUM_VENDOR_IN, 64),
};

uint8_t const desc_hs_configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, 0x00, 250),
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC, 4, EPNUM_CDC_NOTIF, 8, EPNUM_CDC_OUT, EPNUM_CDC_IN, 512),
    TUD_VENDOR_IN_ONLY_DESCRIPTOR(ITF_NUM_VENDOR, 5, EPNUM_VENDOR_IN, 512),
};

uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
    return (tud_speed_get() == TUSB_SPEED_HIGH) ? desc_hs_configuration : desc_fs_configuration;
}

tusb_desc_device_qualifier_t const desc_qualifier = {
    .bLength = sizeof(tusb_desc_device_qualifier_t),
    .bDescriptorType = TUSB_DESC_DEVICE_QUALIFIER,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .bNumConfigurations = 0x01,
    .bReserved = 0
};

uint8_t const *tud_descriptor_device_qualifier_cb(void)
{
    return (uint8_t const *)&desc_qualifier;
}

uint8_t const *tud_descriptor_other_speed_configuration_cb(uint8_t index)
{
    (void)index;
    return (tud_speed_get() == TUSB_SPEED_HIGH) ? desc_fs_configuration : desc_hs_configuration;
}

/* Windows 看到 MSFT100 后再问一次，这里回答图像接口用系统自带的 WinUSB。 */
static uint8_t const desc_ms_os_10_string[18] = {
    0x12, 0x03,
    'M', 0, 'S', 0, 'F', 0, 'T', 0, '1', 0, '0', 0, '0', 0,
    VENDOR_REQUEST_MICROSOFT, 0x00
};

static uint8_t const desc_ms_os_10_compat[] = {
    U32_TO_U8S_LE(40), U16_TO_U8S_LE(0x0100), U16_TO_U8S_LE(0x0004),
    1, 0, 0, 0, 0, 0, 0, 0,
    ITF_NUM_VENDOR, 1,
    'W', 'I', 'N', 'U', 'S', 'B', 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0
};

static uint8_t const desc_ms_os_10_prop[] = {
    U32_TO_U8S_LE(0x0000008E), U16_TO_U8S_LE(0x0100), U16_TO_U8S_LE(0x0005), U16_TO_U8S_LE(1),
    U32_TO_U8S_LE(0x00000084), U32_TO_U8S_LE(1), U16_TO_U8S_LE(0x0028),
    'D', 0, 'e', 0, 'v', 0, 'i', 0, 'c', 0, 'e', 0,
    'I', 0, 'n', 0, 't', 0, 'e', 0, 'r', 0, 'f', 0,
    'a', 0, 'c', 0, 'e', 0, 'G', 0, 'U', 0, 'I', 0,
    'D', 0, 0, 0,
    U32_TO_U8S_LE(0x0000004E),
    '{', 0, '9', 0, '7', 0, '5', 0, 'F', 0, '4', 0, '4', 0, 'D', 0, '9', 0, '-', 0,
    '0', 0, 'D', 0, '0', 0, '8', 0, '-', 0, '4', 0, '3', 0, 'F', 0, 'D', 0, '-', 0,
    '8', 0, 'B', 0, '3', 0, 'E', 0, '-', 0, '1', 0, '2', 0, '7', 0, 'C', 0, 'A', 0,
    '8', 0, 'A', 0, 'F', 0, 'F', 0, 'F', 0, '9', 0, 'D', 0, '}', 0, 0, 0
};

bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const *request)
{
    if (request->bmRequestType_bit.type != TUSB_REQ_TYPE_VENDOR) {
        return false;
    }
    if (request->bRequest == VENDOR_REQUEST_CAM) {
        if (stage == CONTROL_STAGE_SETUP) {
            pc_host_bulk_set_preview(request->wValue != 0);
            return tud_control_status(rhport, request);
        }
        return true;
    }
    if (request->bRequest != VENDOR_REQUEST_MICROSOFT) {
        return false;
    }
    if (stage != CONTROL_STAGE_SETUP) {
        return true;
    }
    if (request->wIndex == 0x0004) {
        return tud_control_xfer(rhport, request, (void *)(uintptr_t)desc_ms_os_10_compat,
                                sizeof(desc_ms_os_10_compat));
    }
    if (request->wIndex == 0x0005) {
        return tud_control_xfer(rhport, request, (void *)(uintptr_t)desc_ms_os_10_prop,
                                sizeof(desc_ms_os_10_prop));
    }
    return false;
}

char const *string_desc_arr[] = {
    (const char[]) { 0x09, 0x04 },
    "Coffee Meter",
    "OV5645 RAW10",
    "40A7",
    "Board CDC",
    "RAW10 Bulk",
};

static uint16_t s_desc_str[33];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    (void)langid;
    if (index == 0xEE) {
        memcpy(s_desc_str, desc_ms_os_10_string, sizeof(desc_ms_os_10_string));
        return s_desc_str;
    }
    uint8_t chr_count;
    if (index == 0) {
        memcpy(&s_desc_str[1], string_desc_arr[0], 2);
        chr_count = 1;
    } else {
        if (index >= sizeof(string_desc_arr) / sizeof(string_desc_arr[0])) {
            return NULL;
        }
        const char *str = string_desc_arr[index];
        chr_count = (uint8_t)strlen(str);
        if (chr_count > 32) {
            chr_count = 32;
        }
        for (uint8_t i = 0; i < chr_count; i++) {
            s_desc_str[1 + i] = str[i];
        }
    }
    s_desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * chr_count + 2));
    return s_desc_str;
}

void tud_mount_cb(void)
{
    /* HS DIEPTXF3 at 0x10C: depth in the high half, in 32-bit words. */
    uint32_t txf = *(volatile uint32_t *)0x5000010Cu;
    ESP_LOGI(TAG, "USB mount ep3 fifo %u bytes", (unsigned)((txf >> 16) * 4u));
}

void tud_umount_cb(void)
{
    pc_host_bulk_set_preview(false);
    ESP_LOGI(TAG, "USB unmount");
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    (void)remote_wakeup_en;
}

void tud_resume_cb(void)
{
}

/* Private ------------------------------------------------------------------- */

static void tusb_task(void *arg)
{
    (void)arg;
    while (1) {
        /* 队列空时阻塞，传输完成立刻排下一包。不空转，IDLE 看门狗仍能跑。 */
        tud_task();
    }
}

/* Public -------------------------------------------------------------------- */

esp_err_t pc_host_init(void)
{
    /* 1. 片内 USB PHY，设备模式，高速。P4 的高速口是 port 1。 */
    usb_phy_config_t phy_conf = {
        .controller = USB_PHY_CTRL_OTG,
        .otg_mode = USB_OTG_MODE_DEVICE,
        .target = USB_PHY_TARGET_INT,
        .otg_speed = USB_PHY_SPEED_HIGH,
    };
    ESP_RETURN_ON_ERROR(usb_new_phy(&phy_conf, &s_phy), TAG, "usb phy");

    /* 2. TinyUSB 设备。描述符里是 CDC 和 Vendor Bulk 两个接口，电脑上仍是一个设备。 */
    tusb_rhport_init_t rh = {
        .role = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_HIGH,
    };
    if (!tusb_init(1, &rh)) {
        ESP_LOGE(TAG, "tusb_init fail");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "USB CDC+Bulk VID=%04X PID=%04X DMA=%d burst=%s",
             USB_VID, USB_PID, CFG_TUD_DWC2_DMA_ENABLE,
#if CFG_TUD_DWC2_HBSTLEN == 4
             "INCR16"
#elif CFG_TUD_DWC2_HBSTLEN == 3
             "INCR8"
#else
             "INCR4"
#endif
             );
    return ESP_OK;
}

esp_err_t pc_host_start(void)
{
    if (xTaskCreatePinnedToCore(tusb_task, "tusb", 4096, NULL, 18, NULL, 1) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_RETURN_ON_ERROR(pc_host_bulk_start(), TAG, "bulk");
    return ESP_OK;
}
