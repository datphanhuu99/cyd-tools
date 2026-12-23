/* Launcher (factory app): chọn firmware /sd/fw/<tên>.bin, chép vào ota_0, boot vào đó. */
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "cyd.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define FW_DIR CYD_SD_MOUNT "/fw"
#define CHUNK 4096

static const char *TAG = "launcher";
static lv_obj_t *s_list, *s_status;
static char s_sel[300];
static lv_obj_t *s_bar, *s_bar_lbl;

static const esp_partition_t *ota0(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
}

/* SHA256 của image đang nằm trong ota_0 (tính 1 lần lúc khởi động) */
static uint8_t s_ota_sha[32];
static bool s_ota_sha_ok;

/* File .bin do ESP-IDF build có SHA256 của image gắn ở 32 byte cuối (hash_appended).
 * Trùng với image trong ota_0 -> fw đó đã được nạp, chạy luôn khỏi ghi flash. */
static bool file_in_ota0(const char *name)
{
    if (!s_ota_sha_ok) return false;
    char path[320];
    snprintf(path, sizeof path, FW_DIR "/%s", name);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t hdr[24], tail[32];
    bool ok = fread(hdr, 1, sizeof hdr, f) == sizeof hdr && hdr[0] == 0xE9 && hdr[23] == 1 /* hash_appended */
              && fseek(f, -32, SEEK_END) == 0 && fread(tail, 1, 32, f) == 32 && memcmp(tail, s_ota_sha, 32) == 0;
    fclose(f);
    return ok;
}

static void set_status(const char *fmt, const char *arg)
{
    if (cyd_lock(1000)) {
        lv_label_set_text_fmt(s_status, fmt, arg);
        cyd_unlock();
    }
}

static void progress(int pct)
{
    if (cyd_lock(1000)) {
        lv_bar_set_value(s_bar, pct, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_bar_lbl, "%d%%", pct);
        cyd_unlock();
    }
}

static void boot_ota0(void)
{
    esp_err_t err = esp_ota_set_boot_partition(ota0());
    if (err != ESP_OK) {
        set_status("Set boot failed: %s", esp_err_to_name(err));
        return;
    }
    cyd_log_printf("boot ota_0");
    cyd_log_flush();
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
}

/* Chép file vào ota_0. esp_ota_end() kiểm tra header + checksum/SHA256 của image. */
static void flash_task(void *arg)
{
    const esp_partition_t *p = ota0();
    char path[320];
    snprintf(path, sizeof path, FW_DIR "/%s", s_sel);
    FILE *f = fopen(path, "rb");
    esp_ota_handle_t h = 0;
    uint8_t *buf = malloc(CHUNK);
    esp_err_t err = ESP_FAIL;
    struct stat st;
    if (!f || !buf || stat(path, &st) != 0) {
        set_status("Cannot open %s", s_sel);
        goto out;
    }
    if (st.st_size > p->size) {
        set_status("File too big: %s", s_sel);
        goto out;
    }
    size_t n = fread(buf, 1, CHUNK, f);
    if (n < 32 || buf[0] != 0xE9) { /* ESP_IMAGE_HEADER_MAGIC */
        set_status("Not an ESP32 image: %s", s_sel);
        goto out;
    }
    set_status("Writing %s ...", s_sel);
    cyd_log_printf("flash %s (%ld B)", path, (long)st.st_size);
    err = esp_ota_begin(p, st.st_size, &h);
    size_t done = 0;
    int last = -1;
    while (err == ESP_OK && n > 0) {
        err = esp_ota_write(h, buf, n);
        done += n;
        int pct = (int)(done * 100 / st.st_size);
        if (pct != last) {
            progress(pct);
            last = pct;
        }
        n = fread(buf, 1, CHUNK, f);
    }
    if (err == ESP_OK) err = esp_ota_end(h);
    else if (h) esp_ota_abort(h);
    if (err != ESP_OK) {
        set_status("Write/verify error: %s", esp_err_to_name(err));
        cyd_log_printf("flash fail %s", esp_err_to_name(err));
        goto out;
    }
    set_status("OK, rebooting into %s", s_sel);
out:
    if (f) fclose(f);
    free(buf);
    if (err == ESP_OK) boot_ota0();
    vTaskDelete(NULL);
}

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
        show_progress();
        xTaskCreate(flash_task, "flash", 6144, NULL, 4, NULL);
    }
}

static void file_cb(lv_event_t *e)
{
    const char *name = lv_list_get_btn_text(s_list, lv_event_get_target(e));
    strlcpy(s_sel, name, sizeof s_sel);
    static const char *btns[] = {"Flash", "Cancel", ""};
    static const char *btns_loaded[] = {"Run", "Reflash", "Cancel", ""};
    bool loaded = file_in_ota0(s_sel);
    lv_obj_t *mb = loaded ? lv_msgbox_create(NULL, "Da nap san (khong can ghi flash)", s_sel, btns_loaded, false)
                          : lv_msgbox_create(NULL, "Flash firmware?", s_sel, btns, false);
    lv_obj_center(mb);
    lv_obj_add_event_cb(mb, confirm_cb, LV_EVENT_VALUE_CHANGED, NULL);
}

static void list_fill(void);
static void run_cb(lv_event_t *e) { boot_ota0(); }

/* ---------- Nhận file qua USB-serial (UART0) ----------
 * Giao thức dòng lệnh (kết thúc \n), dùng bởi tools/cyd-push.py:
 *   CYDPING                    -> PONG
 *   CYDBAUD <baud>             -> OK, rồi đổi baud
 *   CYDLS                      -> F <tên> <size> ... END
 *   CYDPUT <tên.bin> <size> <crc32>  -> OK; nhận từng khối 4096 B, mỗi khối trả A; cuối DONE | ERR <lý do>
 *   CYDRUN <tên.bin>           -> OK; fw đã có trong ota_0 thì boot luôn, không thì nạp rồi boot
 * Dòng không nhận ra bị bỏ qua; log ESP có thể xen vào, phía PC chỉ đọc các từ khoá trên. */
#define PCU UART_NUM_0
#define BLK 4096

static uint32_t crc32_upd(uint32_t crc, const uint8_t *p, size_t n) /* giống zlib.crc32 */
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1));
    }
    return ~crc;
}

static void pc_say(const char *fmt, ...)
{
    char b[96];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    uart_write_bytes(PCU, "\n", 1);
    uart_write_bytes(PCU, b, n);
    uart_write_bytes(PCU, "\n", 1);
}

static bool name_ok(const char *n)
{
    size_t l = strlen(n);
    return l > 4 && l < 64 && !strchr(n, '/') && n[0] != '.' && strcasecmp(n + l - 4, ".bin") == 0;
}

static void refresh_list(void)
{
    if (cyd_lock(1000)) {
        list_fill();
        cyd_unlock();
    }
}

static void pc_put(const char *name, long size, uint32_t crc_want)
{
    if (!cyd_sd_mounted()) { pc_say("ERR no sd"); return; }
    if (!name_ok(name) || size <= 0 || size > (long)ota0()->size) { pc_say("ERR bad args"); return; }
    char tmp[96], dst[96];
    mkdir(FW_DIR, 0775);
    snprintf(tmp, sizeof tmp, FW_DIR "/%s.tmp", name);
    snprintf(dst, sizeof dst, FW_DIR "/%s", name);
    FILE *f = fopen(tmp, "wb");
    uint8_t *buf = malloc(BLK);
    if (!f || !buf) { pc_say("ERR open"); goto out; }
    set_status("Receiving %s ...", name);
    pc_say("OK");
    uint32_t crc = 0;
    long left = size;
    while (left > 0) {
        int want = left > BLK ? BLK : left, got = 0;
        while (got < want) {
            int n = uart_read_bytes(PCU, buf + got, want - got, pdMS_TO_TICKS(3000));
            if (n <= 0) { pc_say("ERR timeout"); goto out; }
            got += n;
        }
        if (fwrite(buf, 1, got, f) != (size_t)got) { pc_say("ERR write"); goto out; }
        crc = crc32_upd(crc, buf, got);
        left -= got;
        pc_say("A");
    }
    fclose(f);
    f = NULL;
    if (crc != crc_want) { remove(tmp); pc_say("ERR crc"); goto out; }
    remove(dst);
    if (rename(tmp, dst) != 0) { pc_say("ERR rename"); goto out; }
    cyd_log_printf("usb put %s %ld B", name, size);
    set_status("Received %s", name);
    pc_say("DONE");
    refresh_list();
out:
    if (f) { fclose(f); remove(tmp); }
    free(buf);
}

static void pc_run(const char *name)
{
    if (!name_ok(name)) { pc_say("ERR bad name"); return; }
    strlcpy(s_sel, name, sizeof s_sel);
    if (file_in_ota0(name)) {
        pc_say("OK loaded");
        uart_wait_tx_done(PCU, pdMS_TO_TICKS(100));
        boot_ota0();
        return;
    }
    char path[96];
    snprintf(path, sizeof path, FW_DIR "/%s", name);
    struct stat st;
    if (stat(path, &st) != 0) { pc_say("ERR not found"); return; }
    pc_say("OK flash");
    if (cyd_lock(1000)) {
        show_progress();
        cyd_unlock();
    }
    xTaskCreate(flash_task, "flash", 6144, NULL, 4, NULL);
}

static void pc_task(void *arg)
{
    char line[128];
    int ln = 0;
    uint8_t c;
    for (;;) {
        if (uart_read_bytes(PCU, &c, 1, portMAX_DELAY) != 1) continue;
        if (c != '\n' && c != '\r') {
            if (ln < (int)sizeof line - 1) line[ln++] = c;
            continue;
        }
        line[ln] = 0;
        ln = 0;
        /* tách tối đa 4 từ bằng khoảng trắng (không dùng sscanf cho nhẹ) */
        char *tok[4] = {0};
        int nt = 0;
        for (char *p = strtok(line, " "); p && nt < 4; p = strtok(NULL, " ")) tok[nt++] = p;
        if (!nt) continue;
        if (strcmp(tok[0], "CYDPING") == 0) pc_say("PONG");
        else if (strcmp(tok[0], "CYDBAUD") == 0 && nt == 2 && atol(tok[1]) >= 9600) {
            pc_say("OK");
            uart_wait_tx_done(PCU, pdMS_TO_TICKS(100));
            uart_set_baudrate(PCU, atol(tok[1]));
        } else if (strcmp(tok[0], "CYDLS") == 0) {
            DIR *d = cyd_sd_mounted() ? opendir(FW_DIR) : NULL;
            struct dirent *e;
            while (d && (e = readdir(d))) {
                char p[300];
                struct stat st;
                snprintf(p, sizeof p, FW_DIR "/%s", e->d_name);
                if (name_ok(e->d_name) && stat(p, &st) == 0)
                    pc_say("F %s %ld%s", e->d_name, (long)st.st_size, file_in_ota0(e->d_name) ? " *" : "");
            }
            if (d) closedir(d);
            pc_say("END");
        } else if (strcmp(tok[0], "CYDPUT") == 0 && nt == 4)
            pc_put(tok[1], atol(tok[2]), (uint32_t)strtoul(tok[3], NULL, 10));
        else if (strcmp(tok[0], "CYDRUN") == 0 && nt == 2) pc_run(tok[1]);
    }
}

static void cal_task(void *arg)
{
    cyd_touch_calibrate();
    vTaskDelete(NULL);
}
static void cal_cb(lv_event_t *e) { xTaskCreate(cal_task, "cal", 4096, NULL, 4, NULL); }

/* (Re)nạp danh sách file .bin trong FW_DIR. Gọi khi đang giữ cyd_lock. */
static void list_fill(void)
{
    lv_obj_clean(s_list);
    int count = 0;
    DIR *d = cyd_sd_mounted() ? opendir(FW_DIR) : NULL;
    struct dirent *e;
    while (d && (e = readdir(d))) {
        size_t n = strlen(e->d_name);
        if (n > 4 && strcasecmp(e->d_name + n - 4, ".bin") == 0) {
            bool cur = file_in_ota0(e->d_name); /* fw đang nằm trong flash: đánh dấu ✓ */
            lv_obj_t *b = lv_list_add_btn(s_list, cur ? LV_SYMBOL_OK : LV_SYMBOL_FILE, e->d_name);
            lv_obj_add_event_cb(b, file_cb, LV_EVENT_CLICKED, NULL);
            count++;
        }
    }
    if (d) closedir(d);
    if (!cyd_sd_mounted()) lv_label_set_text(s_status, "No SD card");
    else if (!count) lv_label_set_text(s_status, "No /sd/fw/*.bin found");
    else lv_label_set_text_fmt(s_status, "%d firmware - tap to flash", count);
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_t *t = lv_label_create(scr);
    lv_label_set_text(t, "CYD Launcher");
    lv_obj_set_style_text_font(t, &lv_font_montserrat_14, 0);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 6, 8);

    /* Nút chạy lại app hiện có trong ota_0 */
    esp_app_desc_t desc;
    if (esp_ota_get_partition_description(ota0(), &desc) == ESP_OK) {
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

void app_main(void)
{
    ESP_ERROR_CHECK(cyd_init("launcher"));
    s_ota_sha_ok = ota0() && esp_partition_get_sha256(ota0(), s_ota_sha) == ESP_OK;
    ESP_LOGI(TAG, "ota_0 sha %02x%02x%02x%02x (%d)", s_ota_sha[0], s_ota_sha[1], s_ota_sha[2], s_ota_sha[3], s_ota_sha_ok);
    ESP_LOGI(TAG, "running from %s", esp_ota_get_running_partition()->label);
    cyd_lock(-1);
    build_ui();
    cyd_unlock();
    uart_driver_install(PCU, BLK * 2 + 256, 1024, 0, NULL, 0);
    xTaskCreate(pc_task, "pc", 4096, NULL, 5, NULL);
    pc_say("CYDL READY");
}
