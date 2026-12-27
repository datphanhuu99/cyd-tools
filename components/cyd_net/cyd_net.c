/* Wi-Fi STA + SoftAP cấu hình (APSTA khi chưa có Wi-Fi/key). */
#include <ctype.h>
#include <string.h>
#include "cyd_net.h"
#include "cyd_net_priv.h"
#include "cyd_settings.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_task_wdt.h"
#include "esp_wifi.h"
#include "cyd_sys.h"
#include "lwip/sockets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define TAG "cyd_net"
cyd_net_cfg_t S;
#define GOT_IP BIT0
#define NSCAN 20
static EventGroupHandle_t s_ev;
static SemaphoreHandle_t s_mx;
static cyd_net_ap_t s_cache[NSCAN];
static int s_ncache;
static volatile bool s_dns;
static volatile bool s_setup, s_ap, s_reconnect;
static char s_stat[48] = "Starting Wi-Fi";

bool cyd_net_ready(void) { return s_ev && (xEventGroupGetBits(s_ev) & GOT_IP); }
const char *cyd_net_status(void) { return s_stat; }
bool cyd_net_setup_needed(void) { return s_setup; }
bool cyd_net_ap_active(void) { return s_ap; }
void cyd_net_free_scan(void) { s_ncache = 0; }

void cyd_net_ip(char *out, size_t n)
{
    esp_netif_ip_info_t info;
    esp_netif_t *nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (cyd_net_ready() && nif && esp_netif_get_ip_info(nif, &info) == ESP_OK) snprintf(out, n, IPSTR, IP2STR(&info.ip));
    else snprintf(out, n, "-");
}

static void wifi_ev(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_ev, GOT_IP);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "Wi-Fi OK, IP " IPSTR, IP2STR(&e->ip_info.ip));
        xEventGroupSetBits(s_ev, GOT_IP);
    }
}

int cyd_net_scan(cyd_net_ap_t *out, int max)
{
    int n = 0;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    wifi_scan_config_t sc = { 0 };
    uint16_t cnt = 20;
    wifi_ap_record_t *recs = malloc(sizeof(*recs) * cnt);
    if (recs && esp_wifi_scan_start(&sc, true) == ESP_OK && esp_wifi_scan_get_ap_records(&cnt, recs) == ESP_OK) {
        for (int k = 0; k < cnt && n < max; k++) {
            if (!recs[k].ssid[0]) continue;
            bool dup = false;
            for (int j = 0; j < n; j++) if (!strcmp(out[j].ssid, (char *)recs[k].ssid)) dup = true;
            if (dup) continue;
            strncpy(out[n].ssid, (char *)recs[k].ssid, 32);
            out[n].ssid[32] = 0;
            out[n++].rssi = recs[k].rssi;
        }
        s_ncache = n < NSCAN ? n : NSCAN;
        memcpy(s_cache, out, sizeof(cyd_net_ap_t) * s_ncache);
    }
    free(recs);
    xSemaphoreGive(s_mx);
    return n;
}

int cyd_net_scan_cached(cyd_net_ap_t *out, int max)
{
    int n = s_ncache < max ? s_ncache : max;
    memcpy(out, s_cache, sizeof(cyd_net_ap_t) * n);
    return n;
}

void cyd_net_connect(const char *ssid, const char *pass)
{
    cyd_set_put(S.ns, "ssid", ssid);
    cyd_set_put(S.ns, "pass", pass ? pass : "");
    s_setup = false;
    s_reconnect = true;
    esp_wifi_disconnect();
}

static void dns_task(void *arg);
static void ap_set(bool on)
{
    if (on == s_ap) return;
    if (on && !cyd_heap_ok(12 * 1024, 16 * 1024)) return;   /* AP + httpd: thiếu RAM thì không bật */
    if (on) {
        wifi_config_t ap = { 0 };
        strcpy((char *)ap.ap.ssid, S.ap_ssid);
        ap.ap.ssid_len = strlen(S.ap_ssid);
        ap.ap.max_connection = 2;
        ap.ap.authmode = WIFI_AUTH_OPEN;
        esp_wifi_set_mode(WIFI_MODE_APSTA);
        esp_wifi_set_config(WIFI_IF_AP, &ap);
        cyd_web_start();
        s_ap = true;
        if (!s_dns) { s_dns = true; xTaskCreate(dns_task, "dns", 3072, NULL, 3, NULL); }
        ESP_LOGI(TAG, "AP '%s' on: http://192.168.4.1/", S.ap_ssid);
    } else {
        esp_wifi_set_mode(WIFI_MODE_STA);
        cyd_net_free_scan();
        ESP_LOGI(TAG, "AP off");
    }
    s_ap = on;
}

/* IP tĩnh tuỳ chọn (NVS ip/gw/mask); trống = DHCP */
static void apply_ip(void)
{
    char ip[20], gw[20], mk[20];
    cyd_set_get(S.ns, "ip", ip, sizeof(ip));
    cyd_set_get(S.ns, "gw", gw, sizeof(gw));
    cyd_set_get(S.ns, "mask", mk, sizeof(mk));
    esp_netif_t *nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info = { 0 };
    if (*ip && *gw && esp_netif_str_to_ip4(ip, &info.ip) == ESP_OK && esp_netif_str_to_ip4(gw, &info.gw) == ESP_OK) {
        if (!*mk || esp_netif_str_to_ip4(mk, &info.netmask) != ESP_OK) esp_netif_str_to_ip4("255.255.255.0", &info.netmask);
        esp_netif_dhcpc_stop(nif);
        esp_netif_set_ip_info(nif, &info);
        ESP_LOGI(TAG, "static IP %s gw %s", ip, gw);
    } else {
        esp_netif_dhcpc_start(nif);
    }
}

/* DNS captive portal: trả 192.168.4.1 cho mọi tên A khi AP bật */
static void dns_task(void *arg)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY) };
    static uint8_t buf[300];
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) < 0) { if (s >= 0) close(s); s_dns = false; vTaskDelete(NULL); }
    struct timeval tv = { .tv_sec = 1 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    while (s_ap) {
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int n = recvfrom(s, buf, sizeof(buf) - 16, 0, (struct sockaddr *)&from, &fl);
        if (n < 12 || (buf[2] & 0x80)) continue;
        int p = 12;
        while (p < n && buf[p]) p += buf[p] + 1;
        p += 5;                                   /* 0 + qtype + qclass */
        if (p > n) continue;
        bool isA = buf[p - 4] == 0 && buf[p - 3] == 1;
        buf[2] = 0x81; buf[3] = 0x80;
        buf[6] = 0; buf[7] = isA ? 1 : 0; buf[8] = buf[9] = buf[10] = buf[11] = 0;
        if (isA) {
            static const uint8_t ans[] = { 0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4, 192, 168, 4, 1 };
            memcpy(buf + p, ans, sizeof(ans));
            p += sizeof(ans);
        }
        sendto(s, buf, p, 0, (struct sockaddr *)&from, fl);
    }
    close(s);
    s_dns = false;
    vTaskDelete(NULL);
}

static bool try_connect(void)
{
    char cfg[33], pass[65];
    cyd_net_ap_t list[NSCAN];
    cyd_set_get(S.ns, "ssid", cfg, sizeof(cfg));
    if (!*cfg) { snprintf(s_stat, sizeof(s_stat), "No Wi-Fi saved"); return false; }
    snprintf(s_stat, sizeof(s_stat), "Scanning...");
    int n = cyd_net_scan(list, NSCAN), pick = -1;
    char want[33];
    size_t i;
    for (i = 0; cfg[i]; i++) want[i] = tolower((unsigned char)cfg[i]);
    want[i] = 0;
    for (int k = 0; k < n && pick < 0; k++) if (!strcmp(list[k].ssid, cfg)) pick = k;
    for (int k = 0; k < n && pick < 0; k++) {
        char low[33];
        for (i = 0; list[k].ssid[i]; i++) low[i] = tolower((unsigned char)list[k].ssid[i]);
        low[i] = 0;
        if (strstr(low, want)) pick = k;
    }
    if (pick < 0) { snprintf(s_stat, sizeof(s_stat), "Wi-Fi not found"); return false; }
    wifi_config_t wc = { 0 };
    strncpy((char *)wc.sta.ssid, list[pick].ssid, sizeof(wc.sta.ssid));
    cyd_set_get(S.ns, "pass", pass, sizeof(pass));
    strncpy((char *)wc.sta.password, pass, sizeof(wc.sta.password));
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    apply_ip();
    snprintf(s_stat, sizeof(s_stat), "Connecting %.28s", list[pick].ssid);
    esp_wifi_connect();
    for (int i = 0; i < 15; i++) {
        esp_task_wdt_reset();
        if (xEventGroupWaitBits(s_ev, GOT_IP, pdFALSE, pdTRUE, pdMS_TO_TICKS(1000)) & GOT_IP) return true;
    }
    esp_wifi_disconnect();
    snprintf(s_stat, sizeof(s_stat), "Wi-Fi failed");
    return false;
}

static void net_task(void *arg)
{
    int fails = 0;
    esp_task_wdt_add(NULL);
    for (;;) {
        esp_task_wdt_reset();
        if (!cyd_net_ready()) {
            s_reconnect = false;
            if (try_connect()) {
                fails = 0;
                s_setup = false;
            } else if (!s_reconnect) {
                char ssid[33];
                cyd_set_get(S.ns, "ssid", ssid, sizeof(ssid));
                if (!*ssid || ++fails >= 2) { s_setup = true; ap_set(true); }
                if (!s_reconnect) { for (int i = 0; i < (*ssid ? 5 : 3); i++) { esp_task_wdt_reset(); vTaskDelay(pdMS_TO_TICKS(1000)); } }
            }
        } else {
            char ip[16];
            bool key = !S.need_key || cyd_set_has(S.ns, S.need_key);
            cyd_net_ip(ip, sizeof(ip));
            snprintf(s_stat, sizeof(s_stat), "Wi-Fi OK %s", ip);
            ap_set(!key);        /* còn thiếu key thì giữ AP để dán key từ điện thoại */
            if (key) cyd_web_start();
            vTaskDelay(pdMS_TO_TICKS(2000));
        }
    }
}

esp_err_t cyd_net_start(const cyd_net_cfg_t *cfg)
{
    S = *cfg;
    s_ev = xEventGroupCreate();
    s_mx = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(sta, S.hostname);
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t wic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wic));
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_ev, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_ev, NULL);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);          /* tắt modem-sleep: giảm trễ + tăng thông lượng (audio base64 ~64 KB/s) */
    xTaskCreatePinnedToCore(net_task, "net", 4096, NULL, 4, NULL, 0);
    return ESP_OK;
}
