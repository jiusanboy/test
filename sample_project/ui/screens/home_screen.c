/* Includes ------------------------------------------------------------------ */

#include "home_screen.h"

#include "brightness_screen.h"
#include "camera_screen.h"
#include "ui_manager.h"

/* Types --------------------------------------------------------------------- */

typedef ui_page_t *(*page_create_fn)(void);

/* Private ------------------------------------------------------------------- */

static void home_on_clicked(lv_event_t *e)
{
    page_create_fn create = lv_event_get_user_data(e);
    if (create) {
        ui_manager_push(create(), NULL);
    }
}

static lv_obj_t *home_add_button(lv_obj_t *parent, const char *tag, page_create_fn create)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, 280, 72);
    lv_obj_add_event_cb(btn, home_on_clicked, LV_EVENT_CLICKED, create);

    lv_obj_t *label = lv_label_create(btn);
    lv_label_set_translation_tag(label, tag);
    lv_obj_center(label);
    return btn;
}

static void home_on_create(ui_page_t *page, void *param)
{
    (void)param;
    lv_obj_t *scr = lv_obj_create(NULL);
    page->container = scr;
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(scr, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(scr, 24, 0);

    home_add_button(scr, "camera", camera_screen_page_create);
    home_add_button(scr, "brightness", brightness_screen_page_create);
}

static void home_on_destroy(ui_page_t *page)
{
    ui_page_delete_container(page);
}

static ui_page_t s_page = {
    .name = "home",
    .on_create = home_on_create,
    .on_destroy = home_on_destroy,
};

/* Public -------------------------------------------------------------------- */

ui_page_t *home_screen_page_create(void)
{
    return &s_page;
}
