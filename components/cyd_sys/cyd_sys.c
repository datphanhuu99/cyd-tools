/* cyd_sys: NVS, SD, config.json, log, điều khiển boot. */
#include <dirent.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "cyd_sys.h"
#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "sdmmc_cmd.h"

#ifndef CYD_SD_KHZ
#define CYD_SD_KHZ 20000
#endif

static const char *TAG = "cyd";
static bool s_sd;
static cJSON *s_cfg;
static const char *s_tool = "tool";
static bool s_launcher;
static FILE *s_log;
static char s_log_path[64];

/* Đếm số lần khởi động liên tiếp chưa "ổn định" để thoát vòng crash */
static RTC_NOINIT_ATTR uint32_t s_boot_magic, s_boot_count;
/* lý do tool về launcher (launcher in ra log rồi xoá): 0x45530000 | mã */
static RTC_NOINIT_ATTR uint32_t s_escape;
#define ESC_MAGIC 0x45530000u
enum { ESC_CRASH = 1, ESC_BOOT_BTN = 2 };
#define BOOT_MAGIC 0xC1D0B007
#define CRASH_LIMIT 3

const char *cyd_tool_name(void) { return s_tool; }
bool cyd_is_launcher(void) { return s_launcher; }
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

const esp_partition_t *cyd_ota0(void)
{
    static const esp_partition_t *p;
    if (!p) p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    return p;
}

esp_err_t cyd_boot_ota0(void)
{
    const esp_partition_t *p = cyd_ota0();
    esp_err_t err = p ? esp_ota_set_boot_partition(p) : ESP_ERR_NOT_FOUND;
    if (err != ESP_OK) return err;
    cyd_log_printf("boot ota_0");
    cyd_log_flush();
    vTaskDelay(pdMS_TO_TICKS(100)); /* cho UART/màn kịp xả */
    esp_restart();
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

/* ---- SD + config + log ---- */
static void sd_mount(void)
{
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI3_HOST;
    host.max_freq_khz = CYD_SD_KHZ;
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
    unsigned ms = (unsigned)(esp_timer_get_time() / 1000);
    fprintf(s_log, "[%u.%03u] ", ms / 1000, ms % 1000);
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

/* ---- bảo vệ heap ---- */
static volatile int64_t s_low_until;   /* cờ tự hết sau 8 s */
static volatile uint32_t s_fail_count;

/* Gọi trong ngữ cảnh cấp phát (có thể ở task bất kỳ): chỉ in bằng ROM printf, không cấp phát. */
static void failed_alloc_cb(size_t size, uint32_t caps, const char *func)
{
    s_low_until = esp_timer_get_time() + 8000000;
    s_fail_count++;
    esp_rom_printf("CYDHEAP alloc fail: %u bytes caps 0x%x in %s (free %u largest %u)\n", (unsigned)size, (unsigned)caps,
                   func ? func : "?", (unsigned)esp_get_free_heap_size(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

bool cyd_heap_low(void) { return esp_timer_get_time() < s_low_until; }
void cyd_heap_clear(void) { s_low_until = 0; }
uint32_t cyd_heap_fail_count(void) { return s_fail_count; }

bool cyd_heap_ok(size_t need_largest, size_t reserve)
{
    size_t big = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    if (big >= need_largest + reserve) return true;
    s_low_until = esp_timer_get_time() + 8000000;
    cyd_log_printf("low memory: need %u+%u, largest %u, free %u", (unsigned)need_largest, (unsigned)reserve, (unsigned)big,
                   (unsigned)esp_get_free_heap_size());
    return false;
}

static const char *reset_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON: return "poweron";
    case ESP_RST_SW: return "sw";
    case ESP_RST_PANIC: return "PANIC";
    case ESP_RST_INT_WDT: return "INT_WDT";
    case ESP_RST_TASK_WDT: return "TASK_WDT";
    case ESP_RST_WDT: return "WDT";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_EXT: return "ext";
    default: return "other";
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
        s_escape = ESC_MAGIC | ESC_CRASH;
        cyd_return_to_launcher();
    }
    static esp_timer_handle_t t;
    esp_timer_create_args_t a = {.callback = stable_cb, .name = "stable"};
    esp_timer_create(&a, &t);
    esp_timer_start_once(t, 10 * 1000000);

    /* 2) Giữ nút BOOT (IO0) trong ~1.5 s đầu -> về launcher.
     * IO0 nối DTR của CH340: lúc cắm cáp, máy tính mở/dò cổng có thể kéo IO0 xuống thoáng qua.
     * Nên chỉ tính khi IO0 đã thấy MỨC CAO trước (người dùng bấm sau khi board chạy) và giữ thấp liên tục 1 s.
     * (Không giữ BOOT lúc cắm điện/nhấn RST: ROM sẽ vào chế độ nạp. Nhấn RST, thả, rồi giữ BOOT.) */
    gpio_set_direction(CYD_BOOT_BTN, GPIO_MODE_INPUT);
    gpio_set_pull_mode(CYD_BOOT_BTN, GPIO_PULLUP_ONLY);
    bool seen_high = false;
    int low = 0;
    for (int i = 0; i < 150; i++) {
        if (gpio_get_level(CYD_BOOT_BTN)) {
            seen_high = true;
            low = 0;
        } else if (seen_high && ++low >= 100) {
            ESP_LOGW(TAG, "BOOT giữ 1 s -> về launcher");
            cyd_led(0, 0, 1);
            s_escape = ESC_MAGIC | ESC_BOOT_BTN;
            cyd_return_to_launcher();
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

esp_err_t cyd_sys_init(const char *tool_name)
{
    s_tool = tool_name;
    s_launcher = strcmp(tool_name, "launcher") == 0;
    cyd_led_init();

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    if (!s_launcher) {
        /* app đã chạy được -> huỷ rollback nếu bật */
        esp_ota_mark_app_valid_cancel_rollback();
        check_escape();
    }
    sd_mount();
    cfg_load();
    log_open();
    if (s_launcher && (s_escape & 0xffff0000u) == ESC_MAGIC) {
        const char *why = (s_escape & 0xffff) == ESC_CRASH ? "crash liên tục" : "giữ nút BOOT";
        ESP_LOGW(TAG, "tool trước về launcher vì: %s", why);
        cyd_log_printf("tool trước về launcher vì: %s", why);
    }
    s_escape = 0;
    heap_caps_register_failed_alloc_callback(failed_alloc_cb);
    ESP_LOGW(TAG, "reset reason: %s (%d)", reset_name(esp_reset_reason()), (int)esp_reset_reason());
    cyd_log_printf("%s start, reset=%s(%d), free heap %u", tool_name, reset_name(esp_reset_reason()), (int)esp_reset_reason(),
                   (unsigned)esp_get_free_heap_size());
    return ESP_OK;
}
