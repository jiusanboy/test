#pragma once

#include "lvgl.h"

#define UI_PAGE_STACK_MAX 4

typedef struct ui_page ui_page_t;

/**
 * Page descriptor. All lifecycle callbacks are optional (NULL skips them):
 * on_create builds container; on_enter/on_exit run when the page gains or
 * loses the foreground; on_destroy runs when the page is popped and must
 * release what on_create acquired (the container can go through
 * ui_page_delete_container()).
 */
struct ui_page {
    const char *name;
    lv_obj_t *container;
    void (*on_create)(ui_page_t *page, void *param);
    void (*on_enter)(ui_page_t *page, void *param);
    void (*on_exit)(ui_page_t *page);
    void (*on_destroy)(ui_page_t *page);
};

/**
 * @brief Asynchronously delete the page container and clear the pointer.
 * @param page Page. Safe no-op when container is NULL.
 * @note Uses lv_obj_delete_async(), safe from outside the LVGL task;
 *       intended for page on_destroy callbacks.
 */
void ui_page_delete_container(ui_page_t *page);

/**
 * @brief Initialize the page stack and load the root page (measurement main page).
 * @note Called when the boot animation ends or is unavailable.
 */
void ui_manager_init(void);

/**
 * @brief Push a page and bring it to the foreground: on_exit the current
 *        page, then on_create (first time)/on_enter the new one.
 * @param page Page descriptor; must be a static object (the stack stores pointers).
 * @param param Passed through to on_create/on_enter.
 * @note Depth is capped at UI_PAGE_STACK_MAX; pushes beyond it are ignored.
 */
void ui_manager_push(ui_page_t *page, void *param);

/**
 * @brief Pop the current page: on_exit and destroy it (on_destroy plus
 *        container deletion), then on_enter the page below.
 *        Back on the root page does nothing.
 */
void ui_manager_back(void);

/**
 * @brief Read the foreground page.
 * @return Top page pointer.
 */
ui_page_t *ui_manager_top(void);

/**
 * @brief Pop pages until the root page is reached.
 */
void ui_manager_pop_to_root(void);
