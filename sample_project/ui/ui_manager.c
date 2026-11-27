/* Includes ------------------------------------------------------------------ */

#include "ui_manager.h"

#include "esp_log.h"
#include "measure_screen.h"
#include "ui_input.h"

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "ui_mgr";

static ui_page_t *s_stack[UI_PAGE_STACK_MAX];
static int s_top = -1;

/* Private ------------------------------------------------------------------- */

static void page_create(ui_page_t *page, void *param)
{
    if (!page->container && page->on_create) {
        page->on_create(page, param);
    }
}

static void page_enter(ui_page_t *page, void *param)
{
    if (page->on_enter) {
        page->on_enter(page, param);
    }
}

static void page_exit(ui_page_t *page)
{
    if (page->on_exit) {
        page->on_exit(page);
    }
}

/* Public -------------------------------------------------------------------- */

void ui_page_delete_container(ui_page_t *page)
{
    if (page && page->container) {
        lv_obj_delete_async(page->container);
        page->container = NULL;
    }
}

static void page_dispose(ui_page_t *page)
{
    page_exit(page);
    if (page->on_destroy) {
        page->on_destroy(page);
    }
}

void ui_manager_init(void)
{
    s_top = -1;
    /* 根页是测量主界面;菜单页(home)由双键同按 2 秒进入 */
    ui_manager_push(measure_screen_page_create(), NULL);
}

ui_page_t *ui_manager_top(void)
{
    return s_top >= 0 ? s_stack[s_top] : NULL;
}

void ui_manager_pop_to_root(void)
{
    while (s_top > 0) {
        ui_manager_back();
    }
}

void ui_manager_push(ui_page_t *page, void *param)
{
    if (!page) {
        return;
    }
    if (s_top >= UI_PAGE_STACK_MAX - 1) {
        ESP_LOGE(TAG, "stack full, cannot push %s", page->name);
        return;
    }
    if (s_top >= 0) {
        page_exit(s_stack[s_top]);
    }
    s_top++;
    s_stack[s_top] = page;
    page_create(page, param);
    page_enter(page, param);
    lv_screen_load(page->container);
    ui_input_bind_screen(page->container);
    ESP_LOGI(TAG, "push %s", page->name);
}

void ui_manager_back(void)
{
    if (s_top <= 0) {
        return;
    }
    ui_page_t *page = s_stack[s_top];
    page_dispose(page);
    s_top--;
    page_enter(s_stack[s_top], NULL);
    lv_screen_load(s_stack[s_top]->container);
    ui_input_bind_screen(s_stack[s_top]->container);
    ESP_LOGI(TAG, "back to %s", s_stack[s_top]->name);
}
