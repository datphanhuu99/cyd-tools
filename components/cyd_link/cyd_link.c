/* cyd_link: server giao thức CYD* trên UART0. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "cyd_link.h"
#include "cyd_fwstore.h"
#include "cyd_sys.h"
#include "driver/uart.h"
#include "esp_intr_alloc.h"
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define PCU UART_NUM_0
#define BLK 4096 /* kích thước khối của giao thức (cyd-push.py) */

static cyd_link_cfg_t s_cfg;
static uint8_t *s_buf;

static void say(const char *fmt, ...)
{
    char b[96];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n >= (int)sizeof b) n = sizeof b - 1;
    uart_write_bytes(PCU, "\n", 1);
    uart_write_bytes(PCU, b, n);
    uart_write_bytes(PCU, "\n", 1);
}

static void status(const char *fmt, const char *arg)
{
    if (!s_cfg.status) return;
    char b[96];
    snprintf(b, sizeof b, fmt, arg);
    s_cfg.status(b, s_cfg.ctx);
}

/* Nhận file. "A" được gửi ngay khi đủ khối, rồi mới ghi SD + CRC: PC gửi khối kế tiếp
 * (nằm trong buffer RX của UART) trong lúc ghi thẻ. Lỗi ghi báo bằng ERR ở chỗ PC chờ A/DONE. */
static void do_put_inner(const char *name, long size, uint32_t crc_want)
{
    cyd_fw_rx_t *rx;
    esp_err_t err = cyd_fw_rx_begin(&rx, name, size);
    if (err != ESP_OK) {
        say(err == ESP_ERR_INVALID_STATE ? "ERR no sd" : err == ESP_ERR_INVALID_ARG ? "ERR bad args" : "ERR open");
        return;
    }
    status("Receiving %s ...", name);
    say("OK");
    long left = size;
    while (left > 0) {
        int want = left > BLK ? BLK : left, got = 0;
        while (got < want) {
            int n = uart_read_bytes(PCU, s_buf + got, want - got, pdMS_TO_TICKS(3000));
            if (n <= 0) {
                say("ERR timeout");
                cyd_fw_rx_abort(rx);
                return;
            }
            got += n;
        }
        left -= got;
        say("A");
        if (cyd_fw_rx_write(rx, s_buf, got) != ESP_OK) {
            say("ERR write");
            cyd_fw_rx_abort(rx);
            return;
        }
    }
    err = cyd_fw_rx_end(rx, crc_want);
    if (err != ESP_OK) {
        say(err == ESP_ERR_INVALID_CRC ? "ERR crc" : "ERR rename");
        return;
    }
    status("Received %s", name);
    say("DONE");
    if (s_cfg.changed) s_cfg.changed(s_cfg.ctx);
}

/* Bộ đệm khối chỉ cấp phát trong lúc nhận file (tool khác cần RAM, vd TLS) */
static void do_put(const char *name, long size, uint32_t crc_want)
{
    s_buf = malloc(BLK);
    if (!s_buf) { say("ERR mem"); return; }
    do_put_inner(name, size, crc_want);
    free(s_buf);
    s_buf = NULL;
}

static void do_run(const char *name)
{
    if (!cyd_fw_name_ok(name)) {
        say("ERR bad name");
        return;
    }
    if (!s_cfg.run) {
        say("ERR not launcher");
        return;
    }
    cyd_fw_ota0_sha_wait(3000);
    bool loaded = cyd_fw_is_loaded(name);
    if (!loaded) {
        char path[96];
        struct stat st;
        snprintf(path, sizeof path, CYD_FW_DIR "/%s", name);
        if (stat(path, &st) != 0) {
            say("ERR not found");
            return;
        }
    }
    say(loaded ? "OK loaded" : "OK flash");
    uart_wait_tx_done(PCU, pdMS_TO_TICKS(100));
    s_cfg.run(name, loaded, s_cfg.ctx);
}

static void ls_cb(const char *name, long size, void *ctx)
{
    say("F %s %ld%s", name, size, cyd_fw_is_loaded(name) ? " *" : "");
}

static volatile bool s_paused, s_idle;

void cyd_link_pause(bool on)
{
    s_paused = on;
    for (int i = 0; on && !s_idle && i < 30; i++) vTaskDelay(pdMS_TO_TICKS(10));
}

static void link_task(void *arg)
{
    static char line[CYD_LINK_LINE_MAX], raw[CYD_LINK_LINE_MAX];
    int ln = 0;
    uint8_t c;
    for (;;) {
        if (s_paused) { s_idle = true; vTaskDelay(pdMS_TO_TICKS(20)); continue; }
        s_idle = false;
        if (uart_read_bytes(PCU, &c, 1, pdMS_TO_TICKS(100)) != 1) continue;
        if (c != '\n' && c != '\r') {
            if (ln < (int)sizeof line - 1) line[ln++] = c;
            continue;
        }
        line[ln] = 0;
        if (s_cfg.line) memcpy(raw, line, ln + 1);
        ln = 0;
        /* tách tối đa 4 từ bằng khoảng trắng */
        char *tok[4] = {0}, *save;
        int nt = 0;
        for (char *p = strtok_r(line, " ", &save); p && nt < 4; p = strtok_r(NULL, " ", &save)) tok[nt++] = p;
        if (!nt) continue;
        if (strcmp(tok[0], "CYDPING") == 0) {
            if (s_cfg.id) say("PONG %s", s_cfg.id);
            else say("PONG");
        }
        else if (strcmp(tok[0], "CYDBAUD") == 0 && nt == 2 && atol(tok[1]) >= 9600) {
            say("OK");
            uart_wait_tx_done(PCU, pdMS_TO_TICKS(100));
            uart_set_baudrate(PCU, atol(tok[1]));
        } else if (strcmp(tok[0], "CYDLS") == 0) {
            cyd_fw_ota0_sha_wait(3000);
            cyd_fw_list(ls_cb, NULL);
            say("END");
        } else if (strcmp(tok[0], "CYDPUT") == 0 && nt == 4)
            do_put(tok[1], atol(tok[2]), (uint32_t)strtoul(tok[3], NULL, 10));
        else if (strcmp(tok[0], "CYDRUN") == 0 && nt == 2) do_run(tok[1]);
        else if (strcmp(tok[0], "CYDBOOT") == 0) {
            say("OK");
            uart_wait_tx_done(PCU, pdMS_TO_TICKS(100));
            cyd_return_to_launcher();
        } else if (s_cfg.line) s_cfg.line(raw, s_cfg.ctx);
    }
}

esp_err_t cyd_link_start(const cyd_link_cfg_t *cfg)
{
    if (cfg) s_cfg = *cfg;
    /* RX buffer chứa được hơn 2 khối: khối kế tiếp về trong lúc đang ghi SD */
    /* ISR trong IRAM: vẫn chạy khi cache tắt (đọc/ghi flash, vd tính SHA ota_0), không thì FIFO
     * 128 B tràn ở 921600 baud và mất dữ liệu. Cần CONFIG_UART_ISR_IN_IRAM=y. */
#if CONFIG_UART_ISR_IN_IRAM
    int flags = ESP_INTR_FLAG_IRAM;
#else
    int flags = 0;
#endif
    esp_err_t err = uart_driver_install(PCU, BLK * 2 + 256, 1024, 0, NULL, flags);
    if (err != ESP_OK) return err;
    if (xTaskCreate(link_task, "cydlink", 4096, NULL, 5, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    say("CYDL READY");
    return ESP_OK;
}
