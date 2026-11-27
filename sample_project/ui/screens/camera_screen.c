/* Includes ------------------------------------------------------------------ */

#include "camera_screen.h"

#include "camera_preview.h"

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "camera.h"
#include "driver/gpio.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "oled.h"
#include "thermo.h"
#include "ui_manager.h"

/* Defines ------------------------------------------------------------------- */

/* 屏的 TE。初始化表里的 0x35 会让 CO5300 在垂直消隐时输出脉冲。 */
#define LCD_TE GPIO_NUM_12

/* 全高 1944 的正中间方块。预览页停留在 GRAY256，离开后再回到 RGB565。 */
#define PREVIEW_W  466
#define PREVIEW_H  466
#define PREVIEW_BYTES ((size_t)PREVIEW_W * PREVIEW_H)
#define PREVIEW_SYNC  ((PREVIEW_BYTES + 63u) & ~63u)
#define SRC_SIDE   1944
#define BIN_SIDE   (SRC_SIDE / 2)
#define SRC_X0     ((CAM_FRAME_W - SRC_SIDE) / 2)
#define SRC_Y0     ((CAM_FRAME_H - SRC_SIDE) / 2)
#define PREVIEW_MS 100

/* 方块左上角已经是偶数。2×2 只用到块内的偶数列和它右边一列。 */
#define UNPACK_X0  SRC_X0
#define UNPACK_SPAN ((((PREVIEW_W - 1) * BIN_SIDE) / PREVIEW_W) * 2 + 2)
#define UNPACK_W   (((UNPACK_SPAN + 3) / 4) * 4)

_Static_assert(SRC_SIDE % 2 == 0, "bayer pair");
_Static_assert(SRC_X0 % 4 == 0, "square x");
_Static_assert(SRC_Y0 % 2 == 0, "square y");
_Static_assert(UNPACK_W % 4 == 0, "unpack width");
_Static_assert(SRC_X0 + SRC_SIDE <= CAM_FRAME_W, "square exceeds width");
_Static_assert(SRC_Y0 + SRC_SIDE <= CAM_FRAME_H, "square exceeds height");
_Static_assert(UNPACK_SPAN <= UNPACK_W, "span");
_Static_assert(SRC_X0 + UNPACK_W <= CAM_FRAME_W, "span exceeds width");
_Static_assert(((PREVIEW_W - 1) * BIN_SIDE) / PREVIEW_W * 2 + 1 < UNPACK_W, "right col");
_Static_assert(SRC_Y0 + ((PREVIEW_H - 1) * BIN_SIDE) / PREVIEW_H * 2 + 1 < CAM_FRAME_H, "bottom row");

/* Types --------------------------------------------------------------------- */

typedef struct {
    int x0;
    int y0;
    int x1;
    int y1;
} hole_t;

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "ui_cam";

static lv_obj_t *s_info;
static lv_obj_t *s_btn;
static lv_obj_t *s_thermo;
static lv_timer_t *s_timer;
static uint8_t *s_frame[2];
static bool s_te_ready;
static volatile bool s_preview_on;
static SemaphoreHandle_t s_te_sem;
static volatile uint32_t s_te_dt_us;
static uint32_t s_te_wait_us;
static int64_t s_send_t0;

bool camera_preview_is_on(void)
{
    return s_preview_on;
}
static uint16_t s_bx[PREVIEW_W];
static uint16_t s_by[PREVIEW_H];
static uint16_t s_even[UNPACK_W];
static uint16_t s_odd[UNPACK_W];
static bool s_ready;
static bool s_logged;
static int64_t s_prev_us;
static int s_fps_x10;
static QueueHandle_t s_free_q;
static QueueHandle_t s_ready_q;
static TaskHandle_t s_preview_task;
static volatile bool s_preview_run;
static uint32_t s_gray_us[2];
static uint8_t *s_pack;
static bool s_holes_ready;
static int s_thermo_mv;
static int s_thermo_temp;

#define PACK_CAP (16 * 1024)

static hole_t s_hole[3];

static void show_thermo(void);

/* Private ------------------------------------------------------------------- */

/* 把三个要避开的控件按从上到下排序。 */
static void holes_sort(void)
{
    for (int i = 1; i < 3; i++) {
        hole_t cur = s_hole[i];
        int j = i - 1;

        while (j >= 0 && s_hole[j].y0 > cur.y0) {
            s_hole[j + 1] = s_hole[j];
            j--;
        }
        s_hole[j + 1] = cur;
    }
}

static void preview_init(void)
{
    if (s_ready) {
        return;
    }
    for (int i = 0; i < PREVIEW_W; i++) {
        s_bx[i] = (uint16_t)(((uint32_t)i * BIN_SIDE) / PREVIEW_W);
    }
    for (int i = 0; i < PREVIEW_H; i++) {
        s_by[i] = (uint16_t)(((uint32_t)i * BIN_SIDE) / PREVIEW_H);
    }
    s_ready = true;
}

/* 水平镜像后的 2×2 是 G B / R G。四个点合成一个 8 位亮度。 */
static uint8_t cell_gray(const uint16_t *even, const uint16_t *odd, int lx)
{
    uint32_t g = ((uint32_t)even[lx] + odd[lx + 1]) >> 1;
    uint32_t b = even[lx + 1];
    uint32_t r = odd[lx];
    uint8_t y = (uint8_t)((r + g * 2 + b) >> 4);

    return y;
}

static void unpack_row(const uint8_t *packed, int frame_y, uint16_t *dst)
{
    const size_t stride = (size_t)CAM_FRAME_W * CAM_RAW10_BPP / 8;
    const size_t groups = UNPACK_W / 4;
    const size_t byte_off = (size_t)frame_y * stride + (UNPACK_X0 / 4) * 5;
    const uint8_t *src = packed + byte_off;

    cam_raw10_sync(packed, byte_off, groups * 5);
    for (size_t g = 0; g < groups; g++) {
        uint8_t lsb = src[4];
        dst[0] = (uint16_t)((src[0] << 2) | (lsb & 3));
        dst[1] = (uint16_t)((src[1] << 2) | ((lsb >> 2) & 3));
        dst[2] = (uint16_t)((src[2] << 2) | ((lsb >> 4) & 3));
        dst[3] = (uint16_t)((src[3] << 2) | (lsb >> 6));
        src += 5;
        dst += 4;
    }
}

static int64_t s_te_edge_us;

static void te_isr(void *arg)
{
    int64_t now = esp_timer_get_time();
    int64_t prev = s_te_edge_us;
    BaseType_t wake = pdFALSE;

    (void)arg;
    if (prev != 0) {
        int64_t dt = now - prev;

        if (dt > 0 && dt < 1000000) {
            s_te_dt_us = (uint32_t)dt;
        }
    }
    s_te_edge_us = now;
    if (s_te_sem) {
        xSemaphoreGiveFromISR(s_te_sem, &wake);
    }
    if (wake == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

static void te_init(void)
{
    gpio_config_t conf = {
        .pin_bit_mask = 1ULL << LCD_TE,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_POSEDGE,
    };
    esp_err_t err;

    if (s_te_ready) {
        return;
    }
    s_te_sem = xSemaphoreCreateBinary();
    if (!s_te_sem) {
        ESP_LOGE(TAG, "TE sem alloc failed");
        return;
    }
    err = gpio_config(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TE gpio config failed: %s", esp_err_to_name(err));
        return;
    }
    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "TE isr service failed: %s", esp_err_to_name(err));
        return;
    }
    err = gpio_isr_handler_add(LCD_TE, te_isr, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TE isr add failed: %s", esp_err_to_name(err));
        return;
    }
    s_te_ready = true;
    ESP_LOGI(TAG, "TE irq GPIO12 posedge");
}

static void render_preview(const uint8_t *packed, uint8_t *gray)
{
    int last_y = -1;

    for (int oy = 0; oy < PREVIEW_H; oy++) {
        int y = SRC_Y0 + (int)s_by[oy] * 2;
        uint8_t *dst = gray + (size_t)oy * PREVIEW_W;

        if (y != last_y) {
            unpack_row(packed, y, s_even);
            unpack_row(packed, y + 1, s_odd);
            last_y = y;
        }
        for (int ox = 0; ox < PREVIEW_W; ox++) {
            *dst++ = cell_gray(s_even, s_odd, (int)s_bx[ox] * 2);
        }
    }
}

static void show_stats(uint32_t compute_us, uint32_t panel_us)
{
    char text[40];
    int64_t now = esp_timer_get_time();

    if (s_prev_us != 0 && now > s_prev_us) {
        s_fps_x10 = (int)(10000000LL / (now - s_prev_us));
    }
    s_prev_us = now;
    snprintf(text, sizeof(text), "%d.%d fps\n%u ms", s_fps_x10 / 10, s_fps_x10 % 10, (unsigned)(compute_us / 1000u));
    lv_label_set_text(s_info, text);
    ESP_LOGI(TAG, "gray %u ms te_wait %u us panel %u ms te_dt %u us",
             (unsigned)(compute_us / 1000u), (unsigned)s_te_wait_us,
             (unsigned)(panel_us / 1000u), (unsigned)s_te_dt_us);
}

static void preview_compute(void *arg)
{
    const size_t frame_bytes = (size_t)CAM_FRAME_W * CAM_RAW10_BPP / 8 * CAM_FRAME_H;

    (void)arg;
    while (s_preview_run) {
        int idx = -1;
        const void *ptr = NULL;
        size_t n = 0;
        bool release = false;
        int64_t t0;

        if (xQueueReceive(s_free_q, &idx, pdMS_TO_TICKS(20)) != pdTRUE) {
            continue;
        }
        if (!s_preview_run || idx < 0 || idx > 1) {
            break;
        }
        t0 = esp_timer_get_time();
        if (!cam_view_lock(&ptr, &n, 0, 0, &release)) {
            xQueueSend(s_free_q, &idx, 0);
            continue;
        }
        if (n >= frame_bytes && s_preview_run) {
            render_preview(ptr, s_frame[idx]);
            esp_cache_msync(s_frame[idx], PREVIEW_SYNC, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
            s_gray_us[idx] = (uint32_t)(esp_timer_get_time() - t0);
        } else {
            n = 0;
        }
        if (release) {
            cam_view_release();
        }
        if (n == 0 || !s_preview_run) {
            xQueueSend(s_free_q, &idx, 0);
            if (!s_preview_run) {
                break;
            }
            continue;
        }
        while (s_preview_run && xQueueSend(s_ready_q, &idx, pdMS_TO_TICKS(20)) != pdTRUE) {
        }
        if (!s_preview_run) {
            xQueueSend(s_free_q, &idx, 0);
            break;
        }
    }
    s_preview_task = NULL;
    vTaskDelete(NULL);
}

static void te_wait_edge(void)
{
    int64_t t0 = esp_timer_get_time();

    if (s_te_sem) {
        xSemaphoreTake(s_te_sem, 0);
        if (xSemaphoreTake(s_te_sem, pdMS_TO_TICKS(30)) != pdTRUE) {
            ESP_LOGW(TAG, "TE sem timeout");
        }
    }
    s_te_wait_us = (uint32_t)(esp_timer_get_time() - t0);
    s_send_t0 = esp_timer_get_time();
}

static void snap_hole(lv_obj_t *obj, hole_t *hole)
{
    lv_area_t area;

    lv_obj_update_layout(obj);
    lv_obj_get_coords(obj, &area);
    hole->x0 = area.x1 & ~1;
    hole->y0 = area.y1 & ~1;
    hole->x1 = (area.x2 + 2) & ~1;
    hole->y1 = (area.y2 + 2) & ~1;
    if (hole->x0 < 0) {
        hole->x0 = 0;
    }
    if (hole->y0 < 0) {
        hole->y0 = 0;
    }
    if (hole->x1 > PREVIEW_W) {
        hole->x1 = PREVIEW_W;
    }
    if (hole->y1 > PREVIEW_H) {
        hole->y1 = PREVIEW_H;
    }
}

static void draw_span(esp_lcd_panel_handle_t panel, const uint8_t *frame, int x, int y, int w, int h)
{
    size_t nbytes;

    if (w <= 0 || h <= 0) {
        return;
    }
    if (x == 0 && w == PREVIEW_W) {
        esp_lcd_panel_draw_bitmap(panel, 0, y, PREVIEW_W, y + h, frame + (size_t)y * PREVIEW_W);
        return;
    }
    nbytes = (size_t)w * (size_t)h;
    if (s_pack && nbytes <= PACK_CAP) {
        uint8_t *dst = s_pack;

        for (int row = 0; row < h; row++) {
            memcpy(dst, frame + ((size_t)y + row) * PREVIEW_W + x, (size_t)w);
            dst += w;
        }
        if (esp_ptr_external_ram(s_pack)) {
            size_t sync = (nbytes + 63u) & ~63u;

            if (sync > PACK_CAP) {
                sync = PACK_CAP & ~63u;
            }
            esp_cache_msync(s_pack, sync, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
        }
        esp_lcd_panel_draw_bitmap(panel, x, y, x + w, y + h, s_pack);
        return;
    }
    for (int row = 0; row < h; row += 2) {
        uint8_t tmp[PREVIEW_W * 2];

        memcpy(tmp, frame + ((size_t)y + row) * PREVIEW_W + x, (size_t)w);
        memcpy(tmp + w, frame + ((size_t)y + row + 1) * PREVIEW_W + x, (size_t)w);
        esp_lcd_panel_draw_bitmap(panel, x, y + row, x + w, y + row + 2, tmp);
    }
}

/* 整幅只写画面。帧率字和返回按钮占住的格子留下，避免每帧盖掉再重画。 */
static void draw_preview_frame(esp_lcd_panel_handle_t panel, const uint8_t *frame)
{
    int y = 0;

    if (!s_holes_ready) {
        snap_hole(s_info, &s_hole[0]);
        snap_hole(s_thermo, &s_hole[1]);
        snap_hole(s_btn, &s_hole[2]);
        holes_sort();
        s_holes_ready = true;
    }
    for (int i = 0; i < 3; i++) {
        draw_span(panel, frame, 0, y, PREVIEW_W, s_hole[i].y0 - y);
        draw_span(panel, frame, 0, s_hole[i].y0, s_hole[i].x0, s_hole[i].y1 - s_hole[i].y0);
        draw_span(panel, frame, s_hole[i].x1, s_hole[i].y0, PREVIEW_W - s_hole[i].x1, s_hole[i].y1 - s_hole[i].y0);
        y = s_hole[i].y1;
    }
    draw_span(panel, frame, 0, y, PREVIEW_W, PREVIEW_H - y);
}

static void camera_tick(lv_timer_t *timer)
{
    int idx = -1;
    esp_lcd_panel_handle_t panel;

    (void)timer;
    if (!s_frame[0] || !s_frame[1] || !s_info || !s_btn || !s_thermo || !s_ready_q) {
        return;
    }
    if (xQueueReceive(s_ready_q, &idx, pdMS_TO_TICKS(50)) != pdTRUE || idx < 0 || idx > 1) {
        return;
    }
    panel = oled_get_panel();
    esp_cache_msync(s_frame[idx], PREVIEW_SYNC, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
    if (!panel) {
        xQueueSend(s_free_q, &idx, portMAX_DELAY);
        return;
    }
    te_wait_edge();
    draw_preview_frame(panel, s_frame[idx]);
    oled_flush_wait();
    show_stats(s_gray_us[idx], s_send_t0 ? (uint32_t)(esp_timer_get_time() - s_send_t0) : 0);
    show_thermo();
    lv_refr_now(lv_display_get_default());
    xQueueSend(s_free_q, &idx, portMAX_DELAY);
    if (!s_logged) {
        s_logged = true;
        ESP_LOGI(TAG, "sample %dx%d from x=%d y=%d -> %dx%d gray256 page, %d ms",
                 SRC_SIDE, SRC_SIDE, SRC_X0, SRC_Y0, PREVIEW_W, PREVIEW_H, PREVIEW_MS);
    }
}

/* 上面一行是 ADC 折算的脚电压，下面一行是温度。探头异常时温度显示横线。这一页是灰阶，标签跟着画面一起是黑白。 */
static void show_thermo(void)
{
    int raw = 0;
    int mv = 0;
    int temp = 0;

    if (!s_thermo) {
        return;
    }
    thermo_get(&raw, &mv, &temp);
    if (!thermo_ready()) {
        return;
    }
    if (mv == s_thermo_mv && temp == s_thermo_temp) {
        return;
    }
    s_thermo_mv = mv;
    s_thermo_temp = temp;
    if (raw <= 0 || raw >= 4095 || temp == THERMO_TEMP_INVALID) {
        lv_label_set_text_fmt(s_thermo, "%d mV\n-- C", mv);
    } else {
        lv_label_set_text_fmt(s_thermo, "%d mV\n%d.%02d C", mv, temp / 100, temp % 100);
    }
}

static void camera_back(lv_event_t *e)
{
    (void)e;
    ui_manager_back();
}

static void camera_on_create(ui_page_t *page, void *param)
{
    (void)param;
    s_holes_ready = false;
    preview_init();
    s_logged = false;
    s_prev_us = 0;
    s_fps_x10 = 0;
    s_thermo_mv = -1;
    s_thermo_temp = THERMO_TEMP_INVALID;

    lv_obj_t *scr = lv_obj_create(NULL);
    page->container = scr;
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    te_init();
    s_frame[0] = heap_caps_aligned_calloc(64, 1, PREVIEW_SYNC, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_frame[1] = heap_caps_aligned_calloc(64, 1, PREVIEW_SYNC, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_frame[0] || !s_frame[1]) {
        ESP_LOGE(TAG, "no preview buffer");
        heap_caps_free(s_frame[0]);
        heap_caps_free(s_frame[1]);
        s_frame[0] = NULL;
        s_frame[1] = NULL;
    }
    if (!s_pack) {
        s_pack = heap_caps_aligned_calloc(64, 1, PACK_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }

    s_info = lv_label_create(scr);
    lv_label_set_text(s_info, "0.0 fps\n0 ms");
    lv_obj_set_width(s_info, 128);
    lv_obj_set_style_text_align(s_info, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(s_info, lv_color_white(), 0);
    lv_obj_set_style_bg_color(s_info, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_info, LV_OPA_70, 0);
    lv_obj_set_style_pad_hor(s_info, 6, 0);
    lv_obj_set_style_pad_ver(s_info, 2, 0);
    lv_obj_align(s_info, LV_ALIGN_TOP_MID, 0, 16);

    s_thermo = lv_label_create(scr);
    lv_label_set_text(s_thermo, "---- mV\n-- C");
    lv_obj_set_width(s_thermo, 96);
    lv_obj_set_style_text_color(s_thermo, lv_color_white(), 0);
    lv_obj_set_style_bg_color(s_thermo, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_thermo, LV_OPA_70, 0);
    lv_obj_set_style_pad_hor(s_thermo, 6, 0);
    lv_obj_set_style_pad_ver(s_thermo, 2, 0);
    lv_obj_align(s_thermo, LV_ALIGN_LEFT_MID, 8, 0);

    s_btn = lv_button_create(scr);
    lv_obj_set_size(s_btn, 160, 48);
    lv_obj_align(s_btn, LV_ALIGN_BOTTOM_MID, 0, -20);
    lv_obj_add_event_cb(s_btn, camera_back, LV_EVENT_CLICKED, NULL);

    lv_obj_t *label = lv_label_create(s_btn);
    lv_label_set_translation_tag(label, "back");
    lv_obj_center(label);
}

static void preview_start(void)
{
    int idx0 = 0;
    int idx1 = 1;

    if (!s_free_q) {
        s_free_q = xQueueCreate(2, sizeof(int));
        s_ready_q = xQueueCreate(2, sizeof(int));
    }
    if (!s_free_q || !s_ready_q) {
        ESP_LOGE(TAG, "preview queue failed");
        return;
    }
    xQueueReset(s_free_q);
    xQueueReset(s_ready_q);
    xQueueSend(s_free_q, &idx0, 0);
    xQueueSend(s_free_q, &idx1, 0);
    s_preview_run = true;
    if (xTaskCreate(preview_compute, "preview", 8192, NULL, 5, &s_preview_task) != pdPASS) {
        s_preview_run = false;
        s_preview_task = NULL;
        ESP_LOGE(TAG, "preview task failed");
    }
}

static void preview_stop(void)
{
    int stop = -1;
    int i;

    s_preview_run = false;
    if (s_free_q) {
        xQueueSend(s_free_q, &stop, 0);
    }
    for (i = 0; i < 50 && s_preview_task; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_preview_task) {
        ESP_LOGW(TAG, "preview task still running");
    }
}

static void camera_on_enter(ui_page_t *page, void *param)
{
    (void)page;
    (void)param;
    s_prev_us = 0;
    s_fps_x10 = 0;
    s_thermo_mv = -1;
    s_thermo_temp = THERMO_TEMP_INVALID;
    show_thermo();
    oled_set_gray256(true);
    lvgl_port_set_gray_output(true);
    if (!s_frame[0] || !s_frame[1] || s_timer) {
        return;
    }
    preview_start();
    if (!s_preview_run) {
        return;
    }
    s_timer = lv_timer_create(camera_tick, PREVIEW_MS, NULL);
    s_preview_on = true;
}

static void camera_on_exit(ui_page_t *page)
{
    (void)page;
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    s_preview_on = false;
    preview_stop();
    lvgl_port_set_gray_output(false);
    oled_set_gray256(false);
    cam_view_release();
}

static void camera_on_destroy(ui_page_t *page)
{
    s_info = NULL;
    s_btn = NULL;
    s_thermo = NULL;
    heap_caps_free(s_frame[0]);
    heap_caps_free(s_frame[1]);
    heap_caps_free(s_pack);
    s_frame[0] = NULL;
    s_frame[1] = NULL;
    s_pack = NULL;
    s_logged = false;
    ui_page_delete_container(page);
}

static ui_page_t s_page = {
    .name = "camera",
    .on_create = camera_on_create,
    .on_enter = camera_on_enter,
    .on_exit = camera_on_exit,
    .on_destroy = camera_on_destroy,
};

/* Public -------------------------------------------------------------------- */

ui_page_t *camera_screen_page_create(void)
{
    return &s_page;
}
