#include <dirent.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "esp_heap_caps.h"
#include <sys/stat.h>
#include "cyd.h"
#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdmmc_cmd.h"

static const char *TAG = "cyd";
static SemaphoreHandle_t s_lv_mutex;
static bool s_sd;
static cJSON *s_cfg;
static const char *s_tool = "tool";
static FILE *s_log;
static char s_log_path[64];

/* Đếm số lần khởi động liên tiếp chưa "ổn định" để thoát vòng crash */
static RTC_NOINIT_ATTR uint32_t s_boot_magic, s_boot_count;
#define BOOT_MAGIC 0xC1D0B007
#define CRASH_LIMIT 3

void cyd_led(bool r, bool g, bool b)
{
    gpio_set_level(CYD_LED_R, !r);
    gpio_set_level(CYD_LED_G, !g);
    gpio_set_level(CYD_LED_B, !b);
}

bool cyd_lock(int timeout_ms)
{
    TickType_t t = timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTakeRecursive(s_lv_mutex, t) == pdTRUE;
}

void cyd_unlock(void) { xSemaphoreGiveRecursive(s_lv_mutex); }

bool cyd_sd_mounted(void) { return s_sd; }
cJSON *cyd_config(void) { return s_cfg; }

static cJSON *cfg_find(const char *key)
{
    if (!s_cfg) return NULL;
    cJSON *sec = cJSON_GetObjectItem(s_cfg, s_tool);
    cJSON *v = sec ? cJSON_GetObjectItem(sec, key) : NULL;
    return v ? v : cJSON_GetObjectItem(s_cfg, key);
}

int cyd_cfg_int(const char *key, int def)
{
    cJSON *v = cfg_find(key);
    if (cJSON_IsNumber(v)) return v->valueint;
    if (cJSON_IsBool(v)) return cJSON_IsTrue(v);
    if (cJSON_IsString(v)) return (int)strtol(v->valuestring, NULL, 0); /* cho phép "0x28" */
    return def;
}

const char *cyd_cfg_str(const char *key, const char *def)
{
    cJSON *v = cfg_find(key);
    return cJSON_IsString(v) ? v->valuestring : def;
}

void cyd_return_to_launcher(void)
{
    const esp_partition_t *f =
        esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL);
    cyd_log_flush();
    if (f) esp_ota_set_boot_partition(f); /* với factory: xoá otadata */
    /* chắc chắn: xoá otadata bằng tay (bootloader thấy otadata trống -> chạy factory) */
    const esp_partition_t *od =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
    if (od) esp_partition_erase_range(od, 0, od->size);
    s_boot_magic = 0;
    esp_restart();
}

static void launcher_btn_cb(lv_event_t *e) { cyd_return_to_launcher(); }

lv_obj_t *cyd_launcher_button(lv_obj_t *parent)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, 96, 28);
    lv_obj_align(b, LV_ALIGN_TOP_LEFT, 2, 2);
    lv_obj_set_style_bg_color(b, lv_palette_main(LV_PALETTE_GREY), 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, LV_SYMBOL_LEFT " Launcher");
    lv_obj_center(l);
    lv_obj_add_event_cb(b, launcher_btn_cb, LV_EVENT_CLICKED, NULL);
    return b;
}

/* ---- SD + config + log ---- */
static void sd_mount(void)
{
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI3_HOST;
    host.max_freq_khz = 20000;
    spi_bus_config_t bus = {.mosi_io_num = CYD_SD_MOSI,
                            .miso_io_num = CYD_SD_MISO,
                            .sclk_io_num = CYD_SD_SCK,
                            .quadwp_io_num = -1,
                            .quadhd_io_num = -1,
                            .max_transfer_sz = 4096};
    if (spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = CYD_SD_CS;
    slot.host_id = SPI3_HOST;
    esp_vfs_fat_mount_config_t mc = {.format_if_mount_failed = false, .max_files = 5, .allocation_unit_size = 0};
    sdmmc_card_t *card;
    esp_err_t err = esp_vfs_fat_sdspi_mount(CYD_SD_MOUNT, &host, &slot, &mc, &card);
    s_sd = err == ESP_OK;
    if (!s_sd) ESP_LOGW(TAG, "Không mount được SD: %s", esp_err_to_name(err));
}

static void cfg_load(void)
{
    FILE *f = s_sd ? fopen(CYD_SD_MOUNT "/config.json", "r") : NULL;
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n > 0 && n < 16384) {
        char *buf = malloc(n + 1);
        if (buf) {
            buf[fread(buf, 1, n, f)] = 0;
            s_cfg = cJSON_Parse(buf);
            if (!s_cfg) ESP_LOGW(TAG, "config.json lỗi cú pháp");
            free(buf);
        }
    }
    fclose(f);
}

static void log_open(void)
{
    if (!s_sd) return;
    char dir[48];
    snprintf(dir, sizeof dir, CYD_SD_MOUNT "/%s", s_tool);
    mkdir(dir, 0775);
    strlcat(dir, "/log", sizeof dir);
    mkdir(dir, 0775);
    int max = 0;
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        int n = atoi(e->d_name);
        if (n > max) max = n;
    }
    if (d) closedir(d);
    snprintf(s_log_path, sizeof s_log_path, "%s/%04d.txt", dir, max + 1);
    s_log = fopen(s_log_path, "w");
    if (!s_log) s_log_path[0] = 0;
}

void cyd_log_write(const void *data, size_t len)
{
    if (s_log) fwrite(data, 1, len, s_log);
}

void cyd_log_printf(const char *fmt, ...)
{
    if (!s_log) return;
    char ts[24];
    int64_t ms = esp_timer_get_time() / 1000;
    snprintf(ts, sizeof ts, "[%lld.%03d] ", ms / 1000, (int)(ms % 1000));
    fputs(ts, s_log);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(s_log, fmt, ap);
    va_end(ap);
    fputc('\n', s_log);
}

void cyd_log_flush(void)
{
    if (s_log) {
        fflush(s_log);
        fsync(fileno(s_log));
    }
}

const char *cyd_log_path(void) { return s_log_path; }

/* ---- LVGL ---- */
static void tick_cb(void *arg) { lv_tick_inc(5); }

static void lvgl_task(void *arg)
{
    int64_t last_flush = 0;
    for (;;) {
        cyd_lock(-1);
        uint32_t wait = lv_timer_handler();
        cyd_unlock();
        int64_t now = esp_timer_get_time();
        if (now - last_flush > 2000000) { /* ghi log ra thẻ mỗi 2 s */
            cyd_log_flush();
            last_flush = now;
        }
        if (wait > 30) wait = 30;
        if (wait < 5) wait = 5;
        vTaskDelay(pdMS_TO_TICKS(wait));
    }
}

static void stable_cb(void *arg) { s_boot_count = 0; } /* chạy ổn 10 s -> reset bộ đếm */

static void check_escape(void)
{
    /* 1) Crash liên tục (WDT/panic) CRASH_LIMIT lần -> về launcher */
    esp_reset_reason_t rr = esp_reset_reason();
    if (s_boot_magic != BOOT_MAGIC || rr == ESP_RST_POWERON) {
        s_boot_magic = BOOT_MAGIC;
        s_boot_count = 0;
    }
    if (rr == ESP_RST_PANIC || rr == ESP_RST_INT_WDT || rr == ESP_RST_TASK_WDT || rr == ESP_RST_WDT)
        s_boot_count++;
    if (s_boot_count >= CRASH_LIMIT) {
        ESP_LOGE(TAG, "Crash %u lần -> về launcher", (unsigned)s_boot_count);
        cyd_return_to_launcher();
    }
    static esp_timer_handle_t t;
    esp_timer_create_args_t a = {.callback = stable_cb, .name = "stable"};
    esp_timer_create(&a, &t);
    esp_timer_start_once(t, 10 * 1000000);

    /* 2) Giữ nút BOOT (IO0) trong ~1 s đầu -> về launcher.
     * (Không giữ BOOT lúc cắm điện/nhấn RST: ROM sẽ vào chế độ nạp. Nhấn RST, thả, rồi giữ BOOT.) */
    gpio_set_direction(CYD_BOOT_BTN, GPIO_MODE_INPUT);
    gpio_set_pull_mode(CYD_BOOT_BTN, GPIO_PULLUP_ONLY);
    int low = 0;
    for (int i = 0; i < 100; i++) {
        if (gpio_get_level(CYD_BOOT_BTN) == 0) {
            if (++low >= 20) {
                ESP_LOGI(TAG, "BOOT giữ -> về launcher");
                cyd_led(0, 0, 1);
                cyd_return_to_launcher();
            }
        } else {
            low = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

esp_err_t cyd_init(const char *tool_name)
{
    s_tool = tool_name;
    bool is_launcher = strcmp(tool_name, "launcher") == 0;
    gpio_config_t led = {.pin_bit_mask = (1ULL << CYD_LED_R) | (1ULL << CYD_LED_G) | (1ULL << CYD_LED_B),
                         .mode = GPIO_MODE_OUTPUT};
    gpio_config(&led);
    cyd_led(0, 0, 0);

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    if (!is_launcher) {
        /* app đã chạy được -> huỷ rollback nếu bật */
        esp_ota_mark_app_valid_cancel_rollback();
        check_escape();
    }

    sd_mount();
    cfg_load();
    log_open();
    cyd_log_printf("%s start, reset=%d", tool_name, esp_reset_reason());

    s_lv_mutex = xSemaphoreCreateRecursiveMutex();
    lv_init();
    static lv_disp_draw_buf_t draw;
    const size_t lines = 20;
    lv_color_t *b1 = heap_caps_malloc(CYD_HRES * lines * sizeof(lv_color_t), MALLOC_CAP_DMA);
    lv_color_t *b2 = heap_caps_malloc(CYD_HRES * lines * sizeof(lv_color_t), MALLOC_CAP_DMA);
    if (!b1 || !b2) return ESP_ERR_NO_MEM;
    lv_disp_draw_buf_init(&draw, b1, b2, CYD_HRES * lines);

    static lv_disp_drv_t disp;
    lv_disp_drv_init(&disp);
    disp.hor_res = CYD_HRES;
    disp.ver_res = CYD_VRES;
    disp.flush_cb = cyd_display_flush;
    disp.draw_buf = &draw;
    cyd_display_init(&disp, cyd_cfg_int("lcd_madctl", 0x68), cyd_cfg_int("lcd_invert", 0));
    lv_disp_t *d = lv_disp_drv_register(&disp);
    lv_theme_t *th = lv_theme_default_init(d, lv_palette_main(LV_PALETTE_BLUE), lv_palette_main(LV_PALETTE_TEAL),
                                           true, LV_FONT_DEFAULT);
    lv_disp_set_theme(d, th);

    cyd_touch_init();
    static lv_indev_drv_t indev;
    lv_indev_drv_init(&indev);
    indev.type = LV_INDEV_TYPE_POINTER;
    indev.read_cb = cyd_touch_read;
    lv_indev_drv_register(&indev);

    const esp_timer_create_args_t ta = {.callback = tick_cb, .name = "lvtick"};
    esp_timer_handle_t tick;
    esp_timer_create(&ta, &tick);
    esp_timer_start_periodic(tick, 5000);
    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 6144, NULL, 5, NULL, 1);
    /* Chưa hiệu chỉnh, hoặc giữ tay trên màn lúc khởi động -> màn hiệu chỉnh */
    if (!cyd_touch_calibrated() || cyd_touch_held(300)) cyd_touch_calibrate();
    ESP_LOGI(TAG, "init xong (SD=%d, log=%s)", s_sd, s_log_path);
    return ESP_OK;
}
