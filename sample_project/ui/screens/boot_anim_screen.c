/* Includes ------------------------------------------------------------------ */

#include "boot_anim_screen.h"

#include <string.h>

#include "driver/jpeg_decode.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "oled.h"
#include "ui_manager.h"

/* 内嵌的序列帧 blob(48 帧 480x480 JPEG + 偏移表头),CMake target_add_binary_data 嵌入 */
extern const uint8_t bootlogo_bin_start[] asm("_binary_bootlogo_bin_start");
extern const uint8_t bootlogo_bin_end[]   asm("_binary_bootlogo_bin_end");

/* Defines ------------------------------------------------------------------- */

/* 源帧 480x480,屏 466x466:中心裁剪 7 像素,不解码缩放,直接 blit */
#define BA_SRC_W        480
#define BA_SRC_H        480
#define BA_CROP_XY      ((BA_SRC_W - OLED_H_RES) / 2)
#define BA_FPS          30
#define BA_DISPLAY_MS   4500 /* 对齐 finca:帧循环播放,总停留 4.5s */

#define BA_BLOB_MAGIC   0x474C5442u /* "BTLG" little-endian */

/* Types --------------------------------------------------------------------- */

typedef struct {
    lv_obj_t   *scr;
    lv_obj_t   *img;
    lv_timer_t *frame_timer;
    lv_timer_t *end_timer;

    jpeg_decoder_handle_t engine;
    uint8_t  *tx;        /* 输入:单帧 JPEG 拷贝(RAM,DMA 用) */
    uint8_t  *rx;        /* 输出:解码后的 RGB565 整帧 */
    uint32_t  tx_size;
    uint32_t  rx_size;

    const uint8_t *frames;   /* 当前帧指针表解析自 blob */
    uint32_t  frame_cnt;
    uint32_t  idx;

    lv_image_dsc_t dsc;
    bool      finished;
} ba_t;

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "boot_anim";

static ba_t s_ba;

/* Private ------------------------------------------------------------------- */

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void ba_cleanup(void)
{
    if (s_ba.frame_timer) {
        lv_timer_delete(s_ba.frame_timer);
        s_ba.frame_timer = NULL;
    }
    if (s_ba.end_timer) {
        lv_timer_delete(s_ba.end_timer);
        s_ba.end_timer = NULL;
    }
    if (s_ba.engine) {
        jpeg_del_decoder_engine(s_ba.engine);
        s_ba.engine = NULL;
    }
    if (s_ba.tx) {
        heap_caps_free(s_ba.tx);
        s_ba.tx = NULL;
    }
    if (s_ba.rx) {
        heap_caps_free(s_ba.rx);
        s_ba.rx = NULL;
    }
    if (s_ba.scr) {
        lv_obj_delete_async(s_ba.scr);
        s_ba.scr = NULL;
        s_ba.img = NULL;
    }
}

/* 播完或失败都从这里进主界面;ui_manager_init 会 lv_screen_load 主页 */
static void ba_finish(void)
{
    if (s_ba.finished) {
        return;
    }
    s_ba.finished = true;
    ba_cleanup();
    ui_manager_init();
    ESP_LOGI(TAG, "boot anim done -> home");
}

/* blob: "BTLG" u16 ver u16 cnt, cnt * u32 offsets, 其后是帧数据 */
static const uint8_t *ba_frame_ptr(uint32_t idx, uint32_t *len)
{
    const uint8_t *base = bootlogo_bin_start;
    uint32_t off = rd_u32(base + 8 + idx * 4);
    uint32_t next = (idx + 1 < s_ba.frame_cnt)
                    ? rd_u32(base + 8 + (idx + 1) * 4)
                    : (uint32_t)(bootlogo_bin_end - bootlogo_bin_start);
    *len = next - off;
    return base + off;
}

static void ba_show_frame(uint32_t idx)
{
    uint32_t len;
    const uint8_t *jpg = ba_frame_ptr(idx, &len);
    uint32_t out_size = 0;
    jpeg_decode_cfg_t decode_cfg = {
        .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
    };

    if (len > s_ba.tx_size) {
        ESP_LOGW(TAG, "frame %lu too big %lu", (unsigned long)idx, (unsigned long)len);
        return;
    }
    memcpy(s_ba.tx, jpg, len);
    if (jpeg_decoder_process(s_ba.engine, &decode_cfg, s_ba.tx, len,
                             s_ba.rx, s_ba.rx_size, &out_size) != ESP_OK) {
        ESP_LOGW(TAG, "decode frame %lu failed", (unsigned long)idx);
        return; /* 留住上一帧 */
    }
    lv_image_set_src(s_ba.img, &s_ba.dsc);
}

static void ba_frame_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    s_ba.idx = (s_ba.idx + 1) % s_ba.frame_cnt;
    ba_show_frame(s_ba.idx);
}

static void ba_end_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    s_ba.end_timer = NULL;
    ba_finish();
}

static esp_err_t ba_setup(void)
{
    const uint8_t *base = bootlogo_bin_start;
    uint32_t blob_len = (uint32_t)(bootlogo_bin_end - bootlogo_bin_start);
    uint32_t max_frame = 0;
    jpeg_decode_engine_cfg_t eng_cfg = {
        .timeout_ms = 100,
    };
    jpeg_decode_memory_alloc_cfg_t in_cfg = {
        .buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER,
    };
    jpeg_decode_memory_alloc_cfg_t out_cfg = {
        .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER,
    };
    size_t actual;

    if (blob_len < 16 || rd_u32(base) != BA_BLOB_MAGIC) {
        ESP_LOGW(TAG, "bootlogo blob missing/bad magic");
        return ESP_ERR_NOT_FOUND;
    }
    s_ba.frame_cnt = (uint32_t)base[6] | ((uint32_t)base[7] << 8);
    if (s_ba.frame_cnt == 0 || 8 + s_ba.frame_cnt * 4 >= blob_len) {
        ESP_LOGW(TAG, "bootlogo blob bad count %lu", (unsigned long)s_ba.frame_cnt);
        return ESP_ERR_INVALID_SIZE;
    }
    for (uint32_t i = 0; i < s_ba.frame_cnt; i++) {
        uint32_t len;
        (void)ba_frame_ptr(i, &len);
        if (len > max_frame) {
            max_frame = len;
        }
    }

    if (jpeg_new_decoder_engine(&eng_cfg, &s_ba.engine) != ESP_OK) {
        ESP_LOGW(TAG, "jpeg engine alloc failed");
        return ESP_ERR_NO_MEM;
    }
    s_ba.tx = jpeg_alloc_decoder_mem(max_frame, &in_cfg, &actual);
    s_ba.tx_size = (uint32_t)actual;
    s_ba.rx = jpeg_alloc_decoder_mem(BA_SRC_W * BA_SRC_H * 2, &out_cfg, &actual);
    s_ba.rx_size = (uint32_t)actual;
    if (!s_ba.tx || !s_ba.rx || s_ba.tx_size < max_frame || s_ba.rx_size < BA_SRC_W * BA_SRC_H * 2) {
        ESP_LOGW(TAG, "jpeg bufs alloc failed");
        return ESP_ERR_NO_MEM;
    }

    s_ba.scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_ba.scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_ba.scr, LV_OPA_COVER, 0);
    s_ba.img = lv_image_create(s_ba.scr);
    lv_obj_center(s_ba.img);

    /* 中心裁剪 466x466:数据指针跳过 7 行 7 列,stride 保持 480 宽 */
    s_ba.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_ba.dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_ba.dsc.header.flags = 0;
    s_ba.dsc.header.w = OLED_H_RES;
    s_ba.dsc.header.h = OLED_V_RES;
    s_ba.dsc.header.stride = BA_SRC_W * 2;
    s_ba.dsc.data_size = BA_SRC_W * 2 * OLED_V_RES;
    s_ba.dsc.data = s_ba.rx + (BA_CROP_XY * BA_SRC_W + BA_CROP_XY) * 2;

    return ESP_OK;
}

/* Public -------------------------------------------------------------------- */

esp_err_t boot_anim_start(void)
{
    memset(&s_ba, 0, sizeof(s_ba));
    if (ba_setup() != ESP_OK) {
        ba_cleanup();
        ui_manager_init(); /* 没动画也要保证进主界面 */
        return ESP_FAIL;
    }
    lv_screen_load(s_ba.scr);
    ba_show_frame(0);

    s_ba.frame_timer = lv_timer_create(ba_frame_timer_cb, 1000 / BA_FPS, NULL);
    s_ba.end_timer = lv_timer_create(ba_end_timer_cb, BA_DISPLAY_MS, NULL);
    if (!s_ba.frame_timer || !s_ba.end_timer) {
        ESP_LOGW(TAG, "lv_timer create failed, skip anim");
        ba_finish(); /* 动画起不来也要保证进主界面 */
        return ESP_FAIL;
    }
    lv_timer_set_repeat_count(s_ba.end_timer, 1);
    ESP_LOGI(TAG, "boot anim playing (%lu frames @ %d fps, %d ms)",
             (unsigned long)s_ba.frame_cnt, BA_FPS, BA_DISPLAY_MS);
    return ESP_OK;
}
