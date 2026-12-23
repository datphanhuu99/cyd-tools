/* Launcher (factory app): chọn firmware /sd/fw/<tên>.bin, chép vào ota_0, boot vào đó.
 * Chỉ là lớp UI: kho firmware = cyd_fwstore, giao thức USB = cyd_link. */
#include <stdio.h>
#include <string.h>
#include "cyd.h"
#include "cyd_fwstore.h"
#include "cyd_link.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static lv_obj_t *s_list, *s_status;
static char s_sel[64];
static lv_obj_t *s_bar, *s_bar_lbl;
static volatile bool s_busy; /* đang nạp flash */

static void set_status(const char *fmt, const char *arg)
{
    if (cyd_lock(1000)) {
        lv_label_set_text_fmt(s_status, fmt, arg);
        cyd_unlock();
    }
}

static void progress(int pct, void *ctx)
{
    if (cyd_lock(1000)) {
        lv_bar_set_value(s_bar, pct, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_bar_lbl, "%d%%", pct);
        cyd_unlock();
    }
}

static void boot_ota0(void)
{
    esp_err_t err = cyd_boot_ota0();
    set_status("Set boot failed: %s", esp_err_to_name(err));
}

static void flash_task(void *arg)
{
    set_status("Writing %s ...", s_sel);
    esp_err_t err = cyd_fw_flash(s_sel, progress, NULL);
    if (err == ESP_OK) {
        set_status("OK, rebooting into %s", s_sel);
        boot_ota0();
    } else if (err == ESP_ERR_OTA_VALIDATE_FAILED) {
        set_status("Not a valid ESP32 image: %s", s_sel);
    } else {
        set_status("Write/verify error: %s", esp_err_to_name(err));
    }
    s_busy = false;
    vTaskDelete(NULL);
}

/* Gọi khi giữ cyd_lock */
static void show_progress(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_add_flag(s_list, LV_OBJ_FLAG_HIDDEN);
    s_bar = lv_bar_create(scr);
    lv_obj_set_size(s_bar, 280, 24);
    lv_obj_align(s_bar, LV_ALIGN_CENTER, 0, 0);
    lv_bar_set_range(s_bar, 0, 100);
    s_bar_lbl = lv_label_create(scr);
    lv_obj_align_to(s_bar_lbl, s_bar, LV_ALIGN_OUT_BOTTOM_MID, 0, 8);
    lv_label_set_text(s_bar_lbl, "0%");
}

static void start_flash(const char *name)
{
    if (s_busy) return;
    s_busy = true;
    strlcpy(s_sel, name, sizeof s_sel);
    if (cyd_lock(1000)) {
        show_progress();
        cyd_unlock();
    }
    xTaskCreate(flash_task, "flash", 4096, NULL, 4, NULL);
}

static void confirm_cb(lv_event_t *e)
{
    lv_obj_t *mb = lv_event_get_current_target(e);
    const char *txt = lv_msgbox_get_active_btn_text(mb);
    bool ok = txt && (strcmp(txt, "Flash") == 0 || strcmp(txt, "Reflash") == 0);
    bool run = txt && strcmp(txt, "Run") == 0;
    lv_msgbox_close(mb);
    if (run) {
        set_status("Already loaded, starting %s", s_sel);
        boot_ota0();
    } else if (ok) {
        start_flash(s_sel);
    }
}

static void file_cb(lv_event_t *e)
{
    const char *name = lv_list_get_btn_text(s_list, lv_event_get_target(e));
    strlcpy(s_sel, name, sizeof s_sel);
    static const char *btns[] = {"Flash", "Cancel", ""};
    static const char *btns_loaded[] = {"Run", "Reflash", "Cancel", ""};
    bool loaded = cyd_fw_is_loaded(s_sel);
    lv_obj_t *mb = loaded ? lv_msgbox_create(NULL, "Da nap san (khong can ghi flash)", s_sel, btns_loaded, false)
                          : lv_msgbox_create(NULL, "Flash firmware?", s_sel, btns, false);
    lv_obj_center(mb);
    lv_obj_add_event_cb(mb, confirm_cb, LV_EVENT_VALUE_CHANGED, NULL);
}

static void run_cb(lv_event_t *e) { boot_ota0(); }

static void cal_task(void *arg)
{
    cyd_touch_calibrate();
    vTaskDelete(NULL);
}
static void cal_cb(lv_event_t *e) { xTaskCreate(cal_task, "cal", 4096, NULL, 4, NULL); }

static void add_item(const char *name, long size, void *ctx)
{
    /* fw đang nằm trong flash: đánh dấu ✓ (khi SHA ota_0 đã tính xong) */
    lv_obj_t *b = lv_list_add_btn(s_list, cyd_fw_is_loaded(name) ? LV_SYMBOL_OK : LV_SYMBOL_FILE, name);
    lv_obj_add_event_cb(b, file_cb, LV_EVENT_CLICKED, NULL);
}

/* (Re)nạp danh sách. Gọi khi đang giữ cyd_lock. */
static void list_fill(void)
{
    lv_obj_clean(s_list);
    int count = cyd_fw_list(add_item, NULL);
    if (count < 0) lv_label_set_text(s_status, "No SD card");
    else if (!count) lv_label_set_text(s_status, "No /sd/fw/*.bin found");
    else lv_label_set_text_fmt(s_status, "%d firmware - tap to flash", count);
}

static void refresh_list(void *ctx)
{
    if (!s_busy && cyd_lock(1000)) {
        list_fill();
        cyd_unlock();
    }
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_t *t = lv_label_create(scr);
    lv_label_set_text(t, "CYD Launcher");
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 6, 8);

    /* Nút chạy lại app hiện có trong ota_0 */
    esp_app_desc_t desc;
    if (cyd_ota0() && esp_ota_get_partition_description(cyd_ota0(), &desc) == ESP_OK) {
        lv_obj_t *b = lv_btn_create(scr);
        lv_obj_set_size(b, 150, 32);
        lv_obj_align(b, LV_ALIGN_TOP_RIGHT, -2, 2);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text_fmt(l, LV_SYMBOL_PLAY " %.12s %.8s", desc.project_name, desc.version);
        lv_obj_center(l);
        lv_obj_add_event_cb(b, run_cb, LV_EVENT_CLICKED, NULL);
    }

    /* Nút hiệu chỉnh cảm ứng */
    lv_obj_t *cb = lv_btn_create(scr);
    lv_obj_set_size(cb, 40, 32);
    lv_obj_align(cb, LV_ALIGN_TOP_RIGHT, -156, 2);
    lv_obj_t *cl = lv_label_create(cb);
    lv_label_set_text(cl, LV_SYMBOL_SETTINGS);
    lv_obj_center(cl);
    lv_obj_add_event_cb(cb, cal_cb, LV_EVENT_CLICKED, NULL);

    s_list = lv_list_create(scr);
    lv_obj_set_size(s_list, CYD_HRES - 8, CYD_VRES - 64);
    lv_obj_align(s_list, LV_ALIGN_TOP_MID, 0, 38);

    s_status = lv_label_create(scr);
    lv_obj_set_width(s_status, CYD_HRES - 8);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_DOT);
    lv_obj_align(s_status, LV_ALIGN_BOTTOM_LEFT, 4, -4);

    list_fill();
}

/* ---- callback của cyd_link (USB) ---- */
static void link_status(const char *msg, void *ctx) { set_status("%s", msg); }

static void link_run(const char *name, bool loaded, void *ctx)
{
    strlcpy(s_sel, name, sizeof s_sel);
    if (loaded) boot_ota0();
    else start_flash(name);
}

void app_main(void)
{
    ESP_ERROR_CHECK(cyd_init("launcher"));
    cyd_lock(-1);
    build_ui();
    cyd_unlock();
    const cyd_link_cfg_t link = {.status = link_status, .changed = refresh_list, .run = link_run};
    ESP_ERROR_CHECK(cyd_link_start(&link));
    printf("\nCYDT ready %u ms heap %u largest %u\n", (unsigned)(esp_timer_get_time() / 1000),
           (unsigned)esp_get_free_heap_size(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    /* SHA ota_0 (~150 ms, đọc flash) tính nền sau khi UI đã hiện, rồi vẽ lại danh sách với dấu ✓ */
    cyd_fw_ota0_sha_start(refresh_list, NULL);
}
