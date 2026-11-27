/* Includes ------------------------------------------------------------------ */

#include "camera.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_ldo_regulator.h"
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/isp.h"
#include "esp_sccb_i2c.h"
#include "esp_cam_sensor.h"
#include "esp_cam_sensor_xclk.h"
#include "esp_cam_ctlr.h"
#include "esp_cam_ctlr_csi.h"
#include "ov5645.h"

/* Defines ------------------------------------------------------------------- */

/* 封装脚号和 GPIO 号不是同一个数。MIPI 时钟和数据线是 P4 专用脚 42–47，不用在这里指定。 */
#define CAM_PWDN  17  /* 封装脚 18，CAM_PWDN。这板低电平掉电，工作时拉高 */
#define CAM_SCL   19  /* 封装脚 20，CAM_I2C_SCL */
#define CAM_SDA   20  /* 封装脚 22，CAM_I2C_SDA */
#define CAM_MCLK  21  /* 封装脚 23，CAM_MCLK。芯片输出 24 MHz */
#define CAM_RST   22  /* 封装脚 24，CAM_RST */

/* 74 脚 VDDO_4 是 LDO 通道 4，1.8 V，先给 21 脚 VDD_IO_0。上面这五根脚都吃这路电。 */
#define CAM_LDO_IO_CHAN  4
#define CAM_LDO_IO_MV    1800
/* 73 脚 VDDO_3 是 LDO 通道 3，2.5 V，接到 41 脚 VDD_MIPI_DPHY。 */
#define CAM_LDO_PHY_CHAN  3
#define CAM_LDO_PHY_MV    2500
#define CAM_XCLK_HZ       24000000

/* RAW10 每像素 10 位，打包后一行字节数是 2592*10/8。 */
#define CAM_FB_MAX  3

/* 短曝光保持 15 帧。曝光长过这一帧时再把总行数拉长，最长支持 200 ms。 */
#define CAM_VTS_15FPS    1969
#define CAM_EXP_MAX_US   200000UL

/* 0x3036=105 时像素时钟回到 84 MHz。10 位、2 lane，每条 lane 840 Mbps。空等不改变这个速率。 */
#define CAM_PLL_MULT   105
#define CAM_LANE_MBPS  840

/* 一行 2844 个像素时钟，像素时钟 84 MHz。占空比按这个一帧长度换算。 */
#define CAM_HTS          2844
#define CAM_PCLK_HZ      84000000UL
#define CAM_EXP_MARGIN   8
/* 上电占空比 30%。15 帧时一帧约 66.7 ms，30% 约 20 ms。 */
#define CAM_DUTY_DEFAULT 30
/* 增益寄存器 = 倍数 × 16。0x3F 约 3.9 倍。允许 1.0 倍到 15.5 倍。 */
#define CAM_GAIN_X16_MIN   16
#define CAM_GAIN_X16_MAX   248
#define CAM_GAIN_X10_MIN   10
#define CAM_GAIN_X10_MAX   155
#define CAM_GAIN_X10_DEFAULT  39

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "ov5645";

static esp_cam_sensor_device_t *s_cam;
static uint8_t *s_fb[CAM_FB_MAX];
static int s_fb_n;
static size_t s_fb_size;
static volatile int s_dma_idx;
static uint8_t *volatile s_done;
static uint8_t *volatile s_hold;
static uint8_t *volatile s_view;
static esp_cam_ctlr_handle_t s_ctlr;
static volatile uint32_t s_frame_n;
static volatile uint32_t s_csi_err_n;
static uint32_t s_exp_us;
static int s_duty;
static int s_gain_x10;
static uint16_t s_vts = CAM_VTS_15FPS;
static portMUX_TYPE s_fb_mux = portMUX_INITIALIZER_UNLOCKED;
static esp_ldo_channel_handle_t s_ldo_io;
static esp_ldo_channel_handle_t s_ldo_phy;
static esp_cam_sensor_xclk_handle_t s_xclk;

/* Hardware ------------------------------------------------------------------ */

/* CSI 要下一帧缓冲时调用。避开 USB 按住的那块，也避开刚完成、还没被按住的那块。 */
static bool IRAM_ATTR s_camera_get_new_vb(esp_cam_ctlr_handle_t handle, esp_cam_ctlr_trans_t *trans, void *user_data)
{
    uint8_t *chosen = NULL;

    (void)handle;
    (void)user_data;
    if (s_fb_n <= 0) {
        trans->buffer = NULL;
        trans->buflen = 0;
        return false;
    }
    portENTER_CRITICAL_ISR(&s_fb_mux);
    for (int n = 0; n < s_fb_n; n++) {
        int idx = s_dma_idx;
        s_dma_idx = (idx + 1) % s_fb_n;
        uint8_t *buf = s_fb[idx];
        if (buf && buf != s_hold && buf != s_view && buf != s_done) {
            chosen = buf;
            break;
        }
    }
    if (!chosen) {
        for (int n = 0; n < s_fb_n; n++) {
            if (s_fb[n] && s_fb[n] != s_hold && s_fb[n] != s_view) {
                chosen = s_fb[n];
                break;
            }
        }
    }
    if (!chosen) {
        chosen = s_fb[0];
    }
    portEXIT_CRITICAL_ISR(&s_fb_mux);
    trans->buffer = chosen;
    trans->buflen = s_fb_size;
    return false;
}

/* 一帧 DMA 完成。这里只记下这块缓冲并计数，帧率在任务里按时间差计算。 */
static bool IRAM_ATTR s_camera_get_finished_trans(esp_cam_ctlr_handle_t handle, esp_cam_ctlr_trans_t *trans, void *user_data)
{
    (void)handle;
    (void)user_data;
    portENTER_CRITICAL_ISR(&s_fb_mux);
    if (trans && trans->buffer) {
        s_done = trans->buffer;
    }
    s_frame_n++;
    portEXIT_CRITICAL_ISR(&s_fb_mux);
    return false;
}

static bool IRAM_ATTR s_camera_on_error(esp_cam_ctlr_handle_t handle, const esp_cam_ctlr_error_event_data_t *edata, void *user_data)
{
    (void)handle;
    (void)edata;
    (void)user_data;
    s_csi_err_n++;
    return false;
}

static void wr_reg(uint16_t addr, uint8_t val)
{
    esp_cam_sensor_reg_val_t r = {.regaddr = addr, .value = val};
    (void)esp_cam_sensor_ioctl(s_cam, ESP_CAM_SENSOR_IOC_S_REG, &r);
}

static uint8_t rd_reg(uint16_t addr)
{
    esp_cam_sensor_reg_val_t r = {.regaddr = addr, .value = 0};
    if (esp_cam_sensor_ioctl(s_cam, ESP_CAM_SENSOR_IOC_G_REG, &r) != ESP_OK) {
        return 0xff;
    }
    return (uint8_t)r.value;
}

/* Private ------------------------------------------------------------------- */

/* 官方表是 5MP YUV422，没有 RAW10。这里改输出格式，并把像素时钟和一帧总行数设成 CAM_FPS。 */
static void apply_raw10_regs(void)
{
    wr_reg(0x4300, 0x00); /* FORMAT_CTRL0: RAW */
    wr_reg(0x501f, 0x03); /* FORMAT_MUX: 坏点校正之后的 RAW */
    wr_reg(0x3034, 0x1a); /* MIPI 位宽改成 10 位 */
    wr_reg(0x3036, CAM_PLL_MULT); /* 10 位模式下把像素时钟拉回 84 MHz */
    wr_reg(0x5000, 0x06); /* 坏点校正打开，输出的是校正后的 Bayer RAW10 */
    wr_reg(0x5001, 0x00); /* 缩放关闭 */
    wr_reg(0x380e, (uint8_t)(CAM_VTS_15FPS >> 8)); /* 一帧总行数高字节，含画面和空等 */
    wr_reg(0x380f, (uint8_t)(CAM_VTS_15FPS & 0xff));
    s_vts = CAM_VTS_15FPS;
    wr_reg(0x3503, 0x03); /* bit0=1 关掉自动曝光；bit1=1 关掉自动增益 */
    (void)cam_set_duty(CAM_DUTY_DEFAULT);
    (void)cam_set_gain_x10(CAM_GAIN_X10_DEFAULT);
}

static uint32_t cam_frame_us(void)
{
    return (uint32_t)((uint64_t)s_vts * CAM_HTS * 1000000ULL / CAM_PCLK_HZ);
}

static uint32_t lines_for_us(uint32_t us)
{
    uint64_t den = (uint64_t)CAM_HTS * 1000000ULL;

    return (uint32_t)(((uint64_t)us * CAM_PCLK_HZ + den - 1ULL) / den);
}

static uint16_t vts_for_us(uint32_t us)
{
    uint32_t vts = lines_for_us(us) + CAM_EXP_MARGIN;

    if (vts < CAM_VTS_15FPS) {
        vts = CAM_VTS_15FPS;
    }
    if (vts > 65535u) {
        vts = 65535u;
    }
    return (uint16_t)vts;
}

static void write_vts(uint16_t vts)
{
    wr_reg(0x380e, (uint8_t)(vts >> 8));
    wr_reg(0x380f, (uint8_t)(vts & 0xff));
    s_vts = vts;
}

static uint32_t cam_max_exp_us(void)
{
    return CAM_EXP_MAX_US;
}

static void write_exposure_units(uint32_t units)
{
    wr_reg(0x3503, 0x03);
    wr_reg(0x3500, (uint8_t)((units >> 16) & 0x0f));
    wr_reg(0x3501, (uint8_t)((units >> 8) & 0xff));
    wr_reg(0x3502, (uint8_t)(units & 0xff));
}

/* Public -------------------------------------------------------------------- */

esp_err_t cam_set_exposure_us(uint32_t us)
{
    uint32_t max_us;
    uint32_t units;
    uint32_t max_units;
    uint32_t frame;
    uint16_t vts;

    if (!s_cam) {
        return ESP_ERR_INVALID_STATE;
    }
    max_us = cam_max_exp_us();
    if (us < 1) {
        us = 1;
    }
    if (us > max_us) {
        us = max_us;
    }
    vts = vts_for_us(us);
    if (vts > s_vts) {
        write_vts(vts);
    }
    units = (uint32_t)((uint64_t)us * CAM_PCLK_HZ / CAM_HTS * 16ULL / 1000000ULL);
    if (units < 16) {
        units = 16;
    }
    max_units = (uint32_t)(s_vts - CAM_EXP_MARGIN) * 16u;
    if (units > max_units) {
        units = max_units;
    }
    write_exposure_units(units);
    if (vts < s_vts) {
        write_vts(vts);
    }
    s_exp_us = (uint32_t)((uint64_t)units * CAM_HTS * 1000000ULL / 16ULL / CAM_PCLK_HZ);
    frame = cam_frame_us();
    s_duty = frame ? (int)(((uint64_t)s_exp_us * 100u + frame / 2u) / frame) : 1;
    if (s_duty < 1) {
        s_duty = 1;
    }
    if (s_duty > 100) {
        s_duty = 100;
    }
    ESP_LOGI(TAG, "已收到曝光调整 %lu.%lu ms vts=%u",
             (unsigned long)(s_exp_us / 1000),
             (unsigned long)((s_exp_us % 1000) / 100),
             (unsigned)s_vts);
    return ESP_OK;
}

uint32_t cam_get_exposure_us(void)
{
    return s_exp_us;
}

uint32_t cam_get_frame_us(void)
{
    return cam_frame_us();
}

uint32_t cam_get_max_exp_us(void)
{
    return cam_max_exp_us();
}

esp_err_t cam_set_duty(int percent)
{
    uint32_t us;
    esp_err_t err;

    if (percent < 1) {
        percent = 1;
    }
    if (percent > 100) {
        percent = 100;
    }
    us = (uint32_t)((uint64_t)cam_frame_us() * (uint32_t)percent / 100u);
    err = cam_set_exposure_us(us);
    if (err == ESP_OK) {
        s_duty = percent;
    }
    return err;
}

int cam_get_duty(void)
{
    return s_duty;
}

esp_err_t cam_set_gain_x10(int x10)
{
    int gain_x16;

    if (!s_cam) {
        return ESP_ERR_INVALID_STATE;
    }
    if (x10 < CAM_GAIN_X10_MIN) {
        x10 = CAM_GAIN_X10_MIN;
    }
    if (x10 > CAM_GAIN_X10_MAX) {
        x10 = CAM_GAIN_X10_MAX;
    }
    gain_x16 = (x10 * 16 + 5) / 10;
    if (gain_x16 < CAM_GAIN_X16_MIN) {
        gain_x16 = CAM_GAIN_X16_MIN;
    }
    if (gain_x16 > CAM_GAIN_X16_MAX) {
        gain_x16 = CAM_GAIN_X16_MAX;
    }
    wr_reg(0x3503, 0x03);
    wr_reg(0x350a, (uint8_t)(((unsigned)gain_x16 >> 8) & 0x03));
    wr_reg(0x350b, (uint8_t)(gain_x16 & 0xff));
    s_gain_x10 = x10;
    ESP_LOGI(TAG, "已收到增益调整 %d.%d x", x10 / 10, x10 % 10);
    return ESP_OK;
}

int cam_get_gain_x10(void)
{
    return s_gain_x10;
}

/* PWDN 先拉低按住掉电，再从 GPIO21 送出 24 MHz，然后拉高工作、放开复位。驱动里的 XCLK 宏是空的，不会自己出时钟。 */
static esp_err_t cam_hw_start(void)
{
    gpio_config_t conf = {
        .pin_bit_mask = (1ULL << CAM_PWDN) | (1ULL << CAM_RST),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&conf), TAG, "gpio");
    gpio_set_level(CAM_PWDN, 0);
    gpio_set_level(CAM_RST, 0);

    esp_cam_sensor_xclk_handle_t xclk = NULL;
    ESP_RETURN_ON_ERROR(
        esp_cam_sensor_xclk_allocate(ESP_CAM_SENSOR_XCLK_ESP_CLOCK_ROUTER, &xclk),
        TAG, "xclk alloc");
    esp_cam_sensor_xclk_config_t xclk_cfg = {
        .esp_clock_router_cfg = {
            .xclk_pin = CAM_MCLK,
            .xclk_freq_hz = CAM_XCLK_HZ,
        },
    };
    esp_err_t err = esp_cam_sensor_xclk_start(xclk, &xclk_cfg);
    if (err != ESP_OK) {
        esp_cam_sensor_xclk_free(xclk);
        ESP_LOGE(TAG, "xclk start failed");
        return err;
    }
    s_xclk = xclk;

    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(CAM_PWDN, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(CAM_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
    return ESP_OK;
}

esp_err_t cam_init(void)
{
    /* 1. 先开 1.8 V。GPIO17/19/20/21/22 由 21 脚 VDD_IO_0 供电，新板这路来自 74 脚 VDDO_4。默认是 0 V。 */
    esp_ldo_channel_config_t ldo_io = {
        .chan_id = CAM_LDO_IO_CHAN,
        .voltage_mv = CAM_LDO_IO_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_io, &s_ldo_io), TAG, "ldo io");

    /* 2. 2.5 V 给 MIPI PHY。通道或电压不对时，I2C 仍可能读到 ID，但 CSI 收不到图。 */
    esp_ldo_channel_config_t ldo_phy = {
        .chan_id = CAM_LDO_PHY_CHAN,
        .voltage_mv = CAM_LDO_PHY_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_phy, &s_ldo_phy), TAG, "ldo phy");
    vTaskDelay(pdMS_TO_TICKS(5));

    /* 3. 送 MCLK，拉高 PWDN，放开复位。 */
    ESP_RETURN_ON_ERROR(cam_hw_start(), TAG, "hw start");

    /* 4. GPIO20/19 做 I2C 主机。SCCB 100 kHz，片内上拉。 */
    i2c_master_bus_config_t i2c_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .sda_io_num = CAM_SDA,
        .scl_io_num = CAM_SCL,
        .i2c_port = I2C_NUM_0,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t i2c = NULL;
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&i2c_cfg, &i2c), TAG, "i2c");

    sccb_i2c_config_t sccb_cfg = {
        .scl_speed_hz = 100000,
        .device_address = OV5645_SCCB_ADDR,
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
    };
    esp_sccb_io_handle_t sccb = NULL;
    ESP_RETURN_ON_ERROR(sccb_new_i2c_io(i2c, &sccb_cfg, &sccb), TAG, "sccb");

    esp_cam_sensor_config_t cam_cfg = {
        .sccb_handle = sccb,
        .reset_pin = -1,             /* 上面已经放开 GPIO22，驱动不要再控 */
        .pwdn_pin = -1,              /* 上面已经把 GPIO17 拉高，驱动不要再控 */
        .xclk_pin = -1,              /* 24 MHz 已从 GPIO21 送出。驱动的 XCLK 宏是空的 */
        .xclk_freq_hz = CAM_XCLK_HZ, /* 告诉驱动外部时钟是 24 MHz，用来套寄存器表 */
        .sensor_port = ESP_CAM_SENSOR_MIPI_CSI,
    };

    /* 5. 读芯片 ID。失败就每 500 ms 再读，波形会反复出现。读到 0x5645 再开 CSI。 */
    for (int attempt = 1;; attempt++) {
        ESP_LOGI(TAG, "read ID attempt %d", attempt);
        s_cam = ov5645_detect(&cam_cfg);
        if (s_cam) {
            break;
        }
        ESP_LOGE(TAG, "detect failed, check SDA=%d SCL=%d RST=%d PWDN=%d MCLK=%d",
                 CAM_SDA, CAM_SCL, CAM_RST, CAM_PWDN, CAM_MCLK);
        esp_err_t rst_err = i2c_master_bus_reset(i2c);
        if (rst_err != ESP_OK) {
            ESP_LOGW(TAG, "i2c bus reset failed: %s", esp_err_to_name(rst_err));
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    ESP_LOGI(TAG, "found %s pid=0x%04x", s_cam->name, s_cam->id.pid);

    /* 6. menuconfig 只编进了 2592x1944 这一种格式，所以第 0 项就是它。用它的时序，不改分辨率。 */
    esp_cam_sensor_format_array_t formats = {0};
    ESP_RETURN_ON_ERROR(esp_cam_sensor_query_format(s_cam, &formats), TAG, "query format");
    const esp_cam_sensor_format_t *fmt = &formats.format_array[0];
    if (fmt->width != CAM_FRAME_W || fmt->height != CAM_FRAME_H) {
        ESP_LOGE(TAG, "format %s is %ux%u, want %ux%u", fmt->name, fmt->width, fmt->height, CAM_FRAME_W, CAM_FRAME_H);
        return ESP_ERR_INVALID_STATE;
    }
    ESP_RETURN_ON_ERROR(esp_cam_sensor_set_format(s_cam, fmt), TAG, "set format");
    ESP_LOGI(TAG, "format %s %ux%u", fmt->name, fmt->width, fmt->height);

    /* 7. set_format() 刚写完 YUV 表，P4 v3 还会改 0x4300。这里改成 RAW10，写入 CAM_FPS 对应的总行数，关掉自动曝光和自动增益，占空比用 CAM_DUTY_DEFAULT。开流只写 0x3008 和 0x4202。 */
    apply_raw10_regs();

    /* 8. 分配 RAW10 缓冲，打包大小是 2592*1944*10/8。要三块：USB 按住一块时，CSI 还能写另一块，并留住最新的一块。 */
    s_fb_size = (size_t)CAM_FRAME_W * CAM_RAW10_BPP / 8 * CAM_FRAME_H;
    for (int i = 0; i < CAM_FB_MAX; i++) {
        s_fb[i] = heap_caps_aligned_calloc(64, 1, s_fb_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_fb[i]) {
            if (i < 2) {
                ESP_LOGE(TAG, "no frame buffer %d, need %u", i, (unsigned)s_fb_size);
                return ESP_ERR_NO_MEM;
            }
            ESP_LOGW(TAG, "frame buffer only %d", i);
            break;
        }
        esp_cache_msync(s_fb[i], s_fb_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
        s_fb_n = i + 1;
    }
    ESP_LOGI(TAG, "RAW10 fb x%d %u bytes", s_fb_n, (unsigned)s_fb_size);

    /* 9. CSI 按真实的 2592x1944 RAW10 接收。5/10/15 帧都用 840 Mbps，空等不改变线上的速度。 */
    uint32_t lane_mbps = CAM_LANE_MBPS;
    esp_cam_ctlr_csi_config_t csi_config = {
        .ctlr_id = 0,
        .h_res = CAM_FRAME_W,
        .v_res = CAM_FRAME_H,
        .lane_bit_rate_mbps = (int)lane_mbps,
        .input_data_color_type = CAM_CTLR_COLOR_RAW10,
        .output_data_color_type = CAM_CTLR_COLOR_RAW10,
        .data_lane_num = fmt->mipi_info.lane_num ? fmt->mipi_info.lane_num : 2,
        .byte_swap_en = false,
        .queue_items = 1,
        .bk_buffer_dis = 1, /* 回调里总是给出缓冲，驱动不必再备一块同样大的备份 */
    };
    ESP_RETURN_ON_ERROR(esp_cam_new_csi_ctlr(&csi_config, &s_ctlr), TAG, "csi init");

    /* 10. 注册回调。已经提供 on_get_new_trans 时，驱动从回调拿缓冲，不再使用 receive 的队列。 */
    esp_cam_ctlr_evt_cbs_t cbs = {
        .on_get_new_trans = s_camera_get_new_vb,
        .on_trans_finished = s_camera_get_finished_trans,
        .on_error = s_camera_on_error,
    };
    ESP_RETURN_ON_ERROR(esp_cam_ctlr_register_event_callbacks(s_ctlr, &cbs, NULL), TAG, "csi cbs");
    ESP_RETURN_ON_ERROR(esp_cam_ctlr_enable(s_ctlr), TAG, "csi enable");

    /* 11. ISP 只放行数据，不处理像素。水平宽度上限 1920，不能直接填 2592。
     *     bypass 时按每行 32 位字计数：2592*10/32 = 810 字。
     *     用 RGB565 的 1620 像素凑出同样的 810 字（1620*16/32）。
     *     这个 1620 只给 ISP 入口数长度，内存里的数据仍是 RAW10。 */
    const uint32_t idi_words = (CAM_FRAME_W * CAM_RAW10_BPP) / 32;
    const uint32_t dummy_hres = (idi_words * 32) / 16;
    esp_isp_processor_cfg_t isp_config = {
        .clk_hz = 160 * 1000 * 1000,
        .input_data_source = ISP_INPUT_DATA_SOURCE_CSI,
        .input_data_color_type = ISP_COLOR_RGB565,
        .output_data_color_type = ISP_COLOR_RGB565,
        .has_line_start_packet = fmt->mipi_info.line_sync_en,
        .has_line_end_packet = fmt->mipi_info.line_sync_en,
        .h_res = dummy_hres,
        .v_res = CAM_FRAME_H,
        .flags = {
            .bypass_isp = 1,
        },
    };
    isp_proc_handle_t isp = NULL;
    ESP_RETURN_ON_ERROR(esp_isp_new_processor(&isp_config, &isp), TAG, "isp");
    ESP_LOGI(TAG, "ISP bypass dummy RGB565 %lux%u words=%lu",
             (unsigned long)dummy_hres, (unsigned)CAM_FRAME_H, (unsigned long)idi_words);

    /* 12. 先让 CSI 开始等数据，再打开传感器输出。 */
    ESP_RETURN_ON_ERROR(esp_cam_ctlr_start(s_ctlr), TAG, "csi start");
    int on = 1;
    ESP_RETURN_ON_ERROR(esp_cam_sensor_ioctl(s_cam, ESP_CAM_SENSOR_IOC_S_STREAM, &on), TAG, "stream");

    /* 13. 开流后只读回核对，不再写寄存器。正常应仍是 4300=0x00 501f=0x03 3034=0x1a 5000=0x06 5001=0x00，3503=0x03，增益=0x3f。 */
    ESP_LOGI(TAG, "RAW10 4300=0x%02x 501f=0x%02x 3034=0x%02x 3036=0x%02x 5000=0x%02x 5001=0x%02x vts=%u 3503=0x%02x exp=%u duty=%d exp_us=%lu gain=0x%03x",
             rd_reg(0x4300), rd_reg(0x501f), rd_reg(0x3034), rd_reg(0x3036),
             rd_reg(0x5000), rd_reg(0x5001),
             ((unsigned)rd_reg(0x380e) << 8) | rd_reg(0x380f),
             rd_reg(0x3503),
             ((unsigned)rd_reg(0x3500) << 16) | ((unsigned)rd_reg(0x3501) << 8) | rd_reg(0x3502),
             cam_get_duty(), (unsigned long)cam_get_exposure_us(),
             ((unsigned)rd_reg(0x350a) << 8) | rd_reg(0x350b));
    ESP_LOGI(TAG, "stream on, frame %lu us, table fps=%d, %u bytes/frame, lane %u Mbps",
             (unsigned long)cam_get_frame_us(), fmt->fps, (unsigned)s_fb_size, lane_mbps);
    return ESP_OK;
}

static void cam_task(void *arg)
{
    /* 14. 每秒用「新收到的帧数 / 经过的秒数」得到实际帧率。帧数来自 DMA 完成回调，不是 receive。 */
    uint32_t last_n = 0;
    int64_t t0 = esp_timer_get_time();

    (void)arg;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        uint32_t now_n = s_frame_n;
        int64_t t1 = esp_timer_get_time();
        float dt_s = (float)(t1 - t0) / 1000000.0f;
        float fps = (dt_s > 0.0f) ? (float)(now_n - last_n) / dt_s : 0.0f;
        ESP_LOGI(TAG, "fps=%.1f frames=%lu csi_err=%lu", fps, (unsigned long)now_n, (unsigned long)s_csi_err_n);
        last_n = now_n;
        t0 = t1;
    }
}

void cam_stat(uint32_t *frame_n, uint32_t *csi_err_n)
{
    if (frame_n) {
        *frame_n = s_frame_n;
    }
    if (csi_err_n) {
        *csi_err_n = s_csi_err_n;
    }
}

static void sync_span(uint8_t *base, size_t off, size_t len)
{
    const size_t line = 64;
    /* 一次失效太长会关掉中断，SPI 和 USB 的中断接不上。 */
    const size_t chunk = 4096;
    size_t start;
    size_t end;
    size_t pos;

    if (!base || len == 0 || off >= s_fb_size) {
        return;
    }
    if (off + len > s_fb_size) {
        len = s_fb_size - off;
    }
    start = off & ~(line - 1);
    end = (off + len + line - 1) & ~(line - 1);
    if (end > s_fb_size) {
        end = s_fb_size;
    }
    for (pos = start; pos < end; pos += chunk) {
        size_t n = end - pos;
        if (n > chunk) {
            n = chunk;
        }
        esp_cache_msync(base + pos, n, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
    }
}

bool cam_hold_raw10(const void **ptr, size_t *len, uint32_t *frame_n)
{
    uint8_t *src = NULL;
    uint32_t fn = 0;

    if (!ptr) {
        return false;
    }
    portENTER_CRITICAL(&s_fb_mux);
    src = s_done;
    fn = s_frame_n;
    if (src && !s_hold) {
        s_hold = src;
    } else {
        src = NULL;
    }
    portEXIT_CRITICAL(&s_fb_mux);
    if (!src) {
        return false;
    }
    sync_span(src, 0, s_fb_size);
    *ptr = src;
    if (len) {
        *len = s_fb_size;
    }
    if (frame_n) {
        *frame_n = fn;
    }
    return true;
}

void cam_unhold_raw10(void)
{
    portENTER_CRITICAL(&s_fb_mux);
    s_hold = NULL;
    portEXIT_CRITICAL(&s_fb_mux);
}

bool cam_view_lock(const void **ptr, size_t *len, size_t sync_off, size_t sync_len, bool *release)
{
    uint8_t *src = NULL;
    bool own = false;

    if (!ptr || !release) {
        return false;
    }
    portENTER_CRITICAL(&s_fb_mux);
    if (s_done && s_hold == s_done) {
        src = s_done;
    } else if (s_done && !s_view) {
        s_view = s_done;
        src = s_done;
        own = true;
    }
    portEXIT_CRITICAL(&s_fb_mux);
    if (!src) {
        return false;
    }
    sync_span(src, sync_off, sync_len);
    *ptr = src;
    if (len) {
        *len = s_fb_size;
    }
    *release = own;
    return true;
}

void cam_view_release(void)
{
    portENTER_CRITICAL(&s_fb_mux);
    s_view = NULL;
    portEXIT_CRITICAL(&s_fb_mux);
}

void cam_raw10_sync(const void *frame, size_t off, size_t len)
{
    sync_span((uint8_t *)frame, off, len);
}

esp_err_t cam_start(void)
{
    if (xTaskCreate(cam_task, "cam", 4096, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
