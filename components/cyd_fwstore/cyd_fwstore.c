/* cyd_fwstore: kho firmware /sd/fw + nạp vào ota_0. */
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "cyd_fwstore.h"
#include "esp_ota_ops.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define CHUNK (16 * 1024) /* khối đọc SD / ghi flash; 2 khối luân phiên */


/* ---------- CRC32 ---------- */
static uint32_t crc32_sw(uint32_t crc, const uint8_t *p, size_t n)
{
    static uint32_t tab[256];
    if (!tab[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1));
            tab[i] = c;
        }
    crc = ~crc;
    while (n--) crc = tab[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

/* 0 = chưa kiểm, 1 = dùng ROM, 2 = dùng bảng */
static int s_crc_impl;

uint32_t cyd_crc32(uint32_t crc, const void *data, size_t n)
{
    if (!s_crc_impl) {
        /* zlib.crc32(b"123456789") = 0xCBF43926; kiểm cả nối tiếp (crc của phần trước làm đầu vào) */
        const uint8_t *v = (const uint8_t *)"123456789";
        bool rom = esp_rom_crc32_le(0, v, 9) == 0xCBF43926u &&
                   esp_rom_crc32_le(esp_rom_crc32_le(0, v, 4), v + 4, 5) == 0xCBF43926u;
        bool sw = crc32_sw(crc32_sw(0, v, 4), v + 4, 5) == 0xCBF43926u;
        s_crc_impl = rom ? 1 : 2;
        printf("\nCYDT crc32 %s (table ok=%d)\n", rom ? "ROM" : "table", sw);
    }
    return s_crc_impl == 1 ? esp_rom_crc32_le(crc, data, n) : crc32_sw(crc, data, n);
}

/* ---------- danh sách ---------- */
bool cyd_fw_name_ok(const char *n)
{
    size_t l = strlen(n);
    return l > 4 && l < 64 && !strchr(n, '/') && n[0] != '.' && strcasecmp(n + l - 4, ".bin") == 0;
}

static void fw_path(char *out, size_t sz, const char *name) { snprintf(out, sz, CYD_FW_DIR "/%s", name); }

int cyd_fw_list(cyd_fw_each_cb cb, void *ctx)
{
    if (!cyd_sd_mounted()) return -1;
    DIR *d = opendir(CYD_FW_DIR);
    if (!d) return 0;
    int count = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!cyd_fw_name_ok(e->d_name)) continue;
        char p[300];
        struct stat st;
        fw_path(p, sizeof p, e->d_name);
        if (stat(p, &st) != 0) continue;
        if (cb) cb(e->d_name, (long)st.st_size, ctx);
        count++;
    }
    closedir(d);
    return count;
}

/* ---------- SHA256 ota_0 ---------- */
static uint8_t s_ota_sha[32];
static volatile bool s_ota_sha_ok;
static volatile int s_sha_state; /* 0 chưa chạy, 1 đang tính, 2 xong */
typedef struct {
    void (*done)(void *);
    void *ctx;
} sha_job_t;

static void sha_task(void *arg)
{
    sha_job_t job = *(sha_job_t *)arg;
    free(arg);
    int64_t t0 = esp_timer_get_time();
    uint8_t sha[32];
    const esp_partition_t *p = cyd_ota0();
    if (p && esp_partition_get_sha256(p, sha) == ESP_OK && !s_ota_sha_ok) {
        memcpy(s_ota_sha, sha, 32);
        s_ota_sha_ok = true;
    }
    s_sha_state = 2;
    printf("\nCYDT ota0sha %s %u ms\n", s_ota_sha_ok ? "ok" : "none", (unsigned)((esp_timer_get_time() - t0) / 1000));
    if (job.done) job.done(job.ctx);
    vTaskDelete(NULL);
}

void cyd_fw_ota0_sha_start(void (*done)(void *ctx), void *ctx)
{
    if (s_sha_state) return;
    sha_job_t *j = malloc(sizeof *j);
    if (!j) return;
    s_sha_state = 1;
    j->done = done;
    j->ctx = ctx;
    /* ưu tiên thấp hơn UI/link: chỉ chạy khi rảnh */
    if (xTaskCreate(sha_task, "fwsha", 4096, j, 2, NULL) != pdPASS) {
        free(j);
        s_sha_state = 0;
    }
}

bool cyd_fw_ota0_sha_wait(int timeout_ms)
{
    if (!s_sha_state) cyd_fw_ota0_sha_start(NULL, NULL);
    for (int t = 0; s_sha_state != 2 && t < timeout_ms; t += 10) vTaskDelay(pdMS_TO_TICKS(10));
    return s_ota_sha_ok;
}

bool cyd_fw_ota0_sha_ready(void) { return s_ota_sha_ok; }

/* SHA256 gắn ở cuối file image (chỉ khi header bật hash_appended) */
static bool file_sha(const char *name, uint8_t out[32])
{
    char path[96];
    fw_path(path, sizeof path, name);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t hdr[24];
    bool ok = fread(hdr, 1, sizeof hdr, f) == sizeof hdr && hdr[0] == 0xE9 && hdr[23] == 1 /* hash_appended */
              && fseek(f, -32, SEEK_END) == 0 && fread(out, 1, 32, f) == 32;
    fclose(f);
    return ok;
}

bool cyd_fw_is_loaded(const char *name)
{
    uint8_t sha[32];
    return s_ota_sha_ok && file_sha(name, sha) && memcmp(sha, s_ota_sha, 32) == 0;
}

/* ---------- nạp SD -> ota_0 ----------
 * Task đọc SD đổ vào 2 khối luân phiên, task gọi ghi flash: thời gian đọc SD chồng lên
 * thời gian xoá/ghi flash. */
typedef struct {
    uint8_t *p;
    int n; /* >0 dữ liệu, 0 = hết file, <0 = lỗi đọc */
} blk_t;
typedef struct {
    int fd; /* read() thẳng vào khối: tránh buffer 128 B của FILE trong newlib */
    QueueHandle_t q_free, q_full;
    volatile bool stop;
    TaskHandle_t waiter;
} reader_t;

static void reader_task(void *arg)
{
    reader_t *r = arg;
    blk_t b;
    for (;;) {
        xQueueReceive(r->q_free, &b, portMAX_DELAY);
        b.n = 0;
        while (!r->stop && b.n < CHUNK) { /* đọc đủ khối (read có thể trả thiếu) */
            int n = read(r->fd, b.p + b.n, CHUNK - b.n);
            if (n < 0) b.n = -1;
            if (n <= 0) break;
            b.n += n;
        }
        xQueueSend(r->q_full, &b, portMAX_DELAY);
        if (b.n <= 0) break;
    }
    xTaskNotifyGive(r->waiter);
    vTaskDelete(NULL);
}

esp_err_t cyd_fw_flash(const char *name, cyd_fw_progress_cb progress, void *ctx)
{
    const esp_partition_t *p = cyd_ota0();
    char path[96];
    fw_path(path, sizeof path, name);
    struct stat st;
    if (!p || !cyd_fw_name_ok(name) || stat(path, &st) != 0) return ESP_ERR_NOT_FOUND;
    if (st.st_size > p->size) return ESP_ERR_INVALID_SIZE;

    reader_t r = {.fd = open(path, O_RDONLY), .waiter = xTaskGetCurrentTaskHandle()};
    uint8_t *mem = malloc(2 * CHUNK);
    r.q_free = xQueueCreate(2, sizeof(blk_t));
    r.q_full = xQueueCreate(2, sizeof(blk_t));
    if (r.fd < 0 || !mem || !r.q_free || !r.q_full) {
        if (r.fd >= 0) close(r.fd);
        free(mem);
        if (r.q_free) vQueueDelete(r.q_free);
        if (r.q_full) vQueueDelete(r.q_full);
        return ESP_ERR_NO_MEM;
    }
    for (int i = 0; i < 2; i++) {
        blk_t b = {.p = mem + i * CHUNK};
        xQueueSend(r.q_free, &b, 0);
    }
    ulTaskNotifyTake(pdTRUE, 0);
    if (xTaskCreate(reader_task, "fwrd", 3072, &r, uxTaskPriorityGet(NULL), NULL) != pdPASS) {
        close(r.fd);
        free(mem);
        vQueueDelete(r.q_free);
        vQueueDelete(r.q_full);
        return ESP_ERR_NO_MEM; /* không có reader thì vòng nhận phía dưới chờ vô hạn */
    }

    cyd_log_printf("flash %s (%ld B)", path, (long)st.st_size);
    int64_t t0 = esp_timer_get_time(), t_begin = 0, t_wait = 0;
    esp_ota_handle_t h = 0;
    esp_err_t err = ESP_OK;
    size_t done = 0;
    int last = -1;
    bool first = true;
    blk_t b;
    for (;;) {
        int64_t tw = esp_timer_get_time();
        xQueueReceive(r.q_full, &b, portMAX_DELAY);
        t_wait += esp_timer_get_time() - tw;
        if (b.n <= 0) {
            if (b.n < 0 && err == ESP_OK) err = ESP_FAIL;
            break; /* reader đã dừng */
        }
        if (err == ESP_OK && first) {
            first = false;
            if (b.n < 32 || b.p[0] != 0xE9) err = ESP_ERR_OTA_VALIDATE_FAILED; /* không phải image ESP32 */
            else {
                int64_t tb = esp_timer_get_time();
                err = esp_ota_begin(p, st.st_size, &h); /* xoá trước vùng cần ghi */
                t_begin = esp_timer_get_time() - tb;
            }
        }
        if (err == ESP_OK) err = esp_ota_write(h, b.p, b.n);
        if (err != ESP_OK) r.stop = true; /* reader trả khối rỗng ở lượt sau */
        done += b.n;
        xQueueSend(r.q_free, &b, portMAX_DELAY);
        int pct = (int)(done * 100 / st.st_size);
        if (err == ESP_OK && progress && pct != last) {
            progress(pct, ctx);
            last = pct;
        }
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY); /* reader đã thoát hẳn */
    close(r.fd);
    free(mem);
    vQueueDelete(r.q_free);
    vQueueDelete(r.q_full);

    if (err == ESP_OK && first) err = ESP_ERR_INVALID_SIZE; /* file rỗng */
    if (err == ESP_OK) err = esp_ota_end(h); /* kiểm header + SHA256 image */
    else if (h) esp_ota_abort(h);
    unsigned ms = (unsigned)((esp_timer_get_time() - t0) / 1000);
    printf("\nCYDT flash %ld B %u ms (erase %u ms, wait sd %u ms) %s\n", (long)st.st_size, ms,
           (unsigned)(t_begin / 1000), (unsigned)(t_wait / 1000), esp_err_to_name(err));
    cyd_log_printf("flash %s: %s, %u ms", name, esp_err_to_name(err), ms);
    if (err == ESP_OK) {
        uint8_t sha[32];
        if (file_sha(name, sha)) {
            memcpy(s_ota_sha, sha, 32);
            s_ota_sha_ok = true;
        } else {
            s_ota_sha_ok = false;
        }
    }
    return err;
}

/* ---------- nhận file ---------- */
struct cyd_fw_rx {
    FILE *f;
    uint32_t crc;
    long left;
    char tmp[96], dst[96];
};

esp_err_t cyd_fw_rx_begin(cyd_fw_rx_t **out, const char *name, long size)
{
    *out = NULL;
    if (!cyd_sd_mounted()) return ESP_ERR_INVALID_STATE;
    const esp_partition_t *p = cyd_ota0();
    if (!cyd_fw_name_ok(name) || size <= 0 || !p || size > (long)p->size) return ESP_ERR_INVALID_ARG;
    cyd_fw_rx_t *rx = calloc(1, sizeof *rx);
    if (!rx) return ESP_FAIL;
    mkdir(CYD_FW_DIR, 0775);
    snprintf(rx->tmp, sizeof rx->tmp, CYD_FW_DIR "/%s.tmp", name);
    fw_path(rx->dst, sizeof rx->dst, name);
    rx->f = fopen(rx->tmp, "wb");
    if (!rx->f) {
        free(rx);
        return ESP_FAIL;
    }
    rx->left = size;
    *out = rx;
    return ESP_OK;
}

esp_err_t cyd_fw_rx_write(cyd_fw_rx_t *rx, const void *data, size_t n)
{
    if ((long)n > rx->left || fwrite(data, 1, n, rx->f) != n) return ESP_FAIL;
    rx->crc = cyd_crc32(rx->crc, data, n);
    rx->left -= n;
    return ESP_OK;
}

void cyd_fw_rx_abort(cyd_fw_rx_t *rx)
{
    if (!rx) return;
    if (rx->f) fclose(rx->f);
    remove(rx->tmp);
    free(rx);
}

esp_err_t cyd_fw_rx_end(cyd_fw_rx_t *rx, uint32_t crc_want)
{
    bool ok = fclose(rx->f) == 0;
    rx->f = NULL;
    esp_err_t err = ESP_OK;
    if (!ok || rx->left != 0) err = ESP_FAIL;
    else if (rx->crc != crc_want) err = ESP_ERR_INVALID_CRC;
    if (err != ESP_OK) {
        cyd_fw_rx_abort(rx);
        return err;
    }
    /* giữ bản cũ dưới tên .bak tới khi rename xong; lỗi thì khôi phục */
    char bak[100];
    snprintf(bak, sizeof bak, "%s.bak", rx->dst);
    remove(bak);
    bool had_old = rename(rx->dst, bak) == 0;
    err = rename(rx->tmp, rx->dst) == 0 ? ESP_OK : ESP_FAIL;
    if (err == ESP_OK) {
        if (had_old) remove(bak);
    } else if (had_old) {
        rename(bak, rx->dst);
    }
    if (err == ESP_OK) {
        /* ghi đè đúng file đang nằm trong ota_0 -> SHA cache vẫn đúng (so theo nội dung) */
        cyd_log_printf("rx %s ok", rx->dst);
        free(rx);
    } else {
        cyd_fw_rx_abort(rx);
    }
    return err;
}
