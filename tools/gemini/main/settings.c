/* Cài đặt NVS (namespace "gemini") + lệnh qua cổng serial (UART0):
 *   key <API_KEY> | key -       lưu / xoá Gemini API key
 *   wifi <ssid> <pass>          lưu Wi-Fi (ssid khớp một phần, không phân biệt hoa thường)
 *   model [tên|auto]            xem / đặt model Live
 *   ask <câu hỏi>               hỏi Gemini
 *   status                      trạng thái
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "app.h"

#define NS "gemini"

void settings_get(const char *k, char *out, size_t n)
{
    nvs_handle_t h;
    size_t len = n;
    out[0] = 0;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_str(h, k, out, &len) != ESP_OK) out[0] = 0;
        nvs_close(h);
    }
}

void settings_set(const char *k, const char *v)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        if (v && *v) nvs_set_str(h, k, v);
        else nvs_erase_key(h, k);
        nvs_commit(h);
        nvs_close(h);
    }
}

bool settings_has(const char *k)
{
    nvs_handle_t h;
    size_t len = 0;
    bool ok = false;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        ok = nvs_get_str(h, k, NULL, &len) == ESP_OK && len > 1;
        nvs_close(h);
    }
    return ok;
}

static void print_status(void)
{
    char k[64], s[33], m[96], ip[16];
    settings_get("key", k, sizeof(k));
    settings_get("ssid", s, sizeof(s));
    settings_get("model", m, sizeof(m));
    net_ip(ip, sizeof(ip));
    printf("GEMINI status: wifi '%s' ip %s | key %s | model %s | %s | heap %u (min %u)\n", s, ip,
           *k ? "set" : "MISSING", *m ? m : "(auto)", gemini_status(),
           (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size());
}

static void run_line(char *l)
{
    char *arg = strchr(l, ' ');
    if (arg) { *arg++ = 0; while (*arg == ' ') arg++; }
    if (!strcmp(l, "key") && arg && *arg) {
        settings_set("key", strcmp(arg, "-") ? arg : "");
        settings_set("model", "");
        printf("GEMINI key saved (%d chars)\n", (int)strlen(arg));
    } else if (!strcmp(l, "wifi") && arg) {
        char *pass = strchr(arg, ' ');
        if (pass) *pass++ = 0;
        settings_set("ssid", arg);
        settings_set("pass", pass ? pass : "");
        printf("GEMINI wifi saved '%s', restarting\n", arg);
        vTaskDelay(pdMS_TO_TICKS(300));
        esp_restart();
    } else if (!strcmp(l, "model")) {
        if (arg && *arg) {
            settings_set("model", strcmp(arg, "auto") ? arg : "");
        }
        char m[96];
        settings_get("model", m, sizeof(m));
        printf("GEMINI model: %s\n", *m ? m : "(auto)");
    } else if (!strcmp(l, "ask") && arg && *arg) {
        printf("GEMINI ask: %s\n", gemini_ask(arg) ? "sent" : "busy");
    } else if (!strcmp(l, "page")) {
        web_dump_page();
    } else if (!strcmp(l, "status")) {
        print_status();
    } else if (*l) {
        printf("GEMINI commands: key <k|-> | wifi <ssid> <pass> | model [x|auto] | ask <text> | status\n");
    }
}

static void serial_task(void *arg)
{
    static char line[300];
    int n = 0;
    for (;;) {
        uint8_t c;
        if (uart_read_bytes(UART_NUM_0, &c, 1, pdMS_TO_TICKS(1000)) != 1) continue;
        if (c == '\r' || c == '\n') {
            line[n] = 0;
            n = 0;
            run_line(line);
        } else if (n < (int)sizeof(line) - 1) {
            line[n++] = c;
        }
    }
}

void serial_start(void)
{
    if (!uart_is_driver_installed(UART_NUM_0)) uart_driver_install(UART_NUM_0, 512, 0, 0, NULL, 0);
    xTaskCreate(serial_task, "serial", 4096, NULL, 3, NULL);
}
