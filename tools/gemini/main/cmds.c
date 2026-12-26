/* Lệnh dòng cho tool gemini (qua hook cb.line của cyd_link, UART0 115200):
 *   key <API_KEY|-> | wifi <ssid một phần> <pass> | model [tên|auto] | ask <câu hỏi> | status
 *   và lệnh chung cyd_settings: set/get/del/has <khoá> */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app.h"
#include "cyd_settings.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static void print_status(void)
{
    char s[33], m[96], ip[16];
    cyd_set_get(NS, "ssid", s, sizeof(s));
    cyd_set_get(NS, "model", m, sizeof(m));
    cyd_net_ip(ip, sizeof(ip));
    printf("GEMINI status: wifi '%s' ip %s | key %s | model %s | %s | heap %u (min %u)\n", s, ip,
           cyd_set_has(NS, "key") ? "set" : "MISSING", *m ? m : "(auto)", gemini_status(),
           (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size());
}

void cmds_line(const char *line, void *ctx)
{
    static char l[300];
    strncpy(l, line, sizeof(l) - 1);
    l[sizeof(l) - 1] = 0;
    char *arg = strchr(l, ' ');
    if (arg) { *arg++ = 0; while (*arg == ' ') arg++; }
    if (!strcmp(l, "key") && arg && *arg) {
        cyd_set_put(NS, "key", strcmp(arg, "-") ? arg : "");
        cyd_set_put(NS, "model", "");
        printf("GEMINI key saved (%d chars)\n", (int)strlen(arg));
    } else if (!strcmp(l, "wifi") && arg) {
        char *pass = strchr(arg, ' ');
        if (pass) *pass++ = 0;
        cyd_net_connect(arg, pass ? pass : "");
        printf("GEMINI wifi saved '%s', connecting\n", arg);
    } else if (!strcmp(l, "model")) {
        char m[96];
        if (arg && *arg) cyd_set_put(NS, "model", strcmp(arg, "auto") ? arg : "");
        cyd_set_get(NS, "model", m, sizeof(m));
        printf("GEMINI model: %s\n", *m ? m : "(auto)");
    } else if (!strcmp(l, "ask") && arg && *arg) {
        printf("GEMINI ask: %s\n", gemini_ask(arg) ? "sent" : "busy");
    } else if (!strcmp(l, "status")) {
        print_status();
    } else if (cyd_set_cmd(NS, line)) {
        /* đã xử lý */
    } else if (*l) {
        printf("GEMINI commands: key <k|-> | wifi <ssid> <pass> | model [x|auto] | ask <text> | status | set/get/del/has <k>\n");
    }
}
