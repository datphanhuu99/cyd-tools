/* Wi-Fi STA: quét, chọn SSID chứa chuỗi đã lưu, nối lại khi mất. */
#include <ctype.h>
#include <string.h>
#include "app.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#define TAG "net"
#define GOT_IP BIT0
static EventGroupHandle_t s_ev;

bool net_ready(void) { return s_ev && (xEventGroupGetBits(s_ev) & GOT_IP); }

void net_ip(char *out, size_t n)
{
    esp_netif_ip_info_t info;
    esp_netif_t *nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (net_ready() && nif && esp_netif_get_ip_info(nif, &info) == ESP_OK) snprintf(out, n, IPSTR, IP2STR(&info.ip));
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

static bool pick_ssid(char *out, size_t n)
{
    static wifi_ap_record_t recs[20];
    wifi_scan_config_t sc = { 0 };
    uint16_t cnt = 20;
    char cfg[33], want[33];
    size_t i;
    settings_get("ssid", cfg, sizeof(cfg));
    if (!*cfg) return false;
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return false;
    esp_wifi_scan_get_ap_records(&cnt, recs);
    ESP_LOGI(TAG, "scan: %d APs, want '%s'", cnt, cfg);
    for (int k = 0; k < cnt && k < 8; k++) ESP_LOGI(TAG, "  AP '%s' ch%d %ddBm", recs[k].ssid, recs[k].primary, recs[k].rssi);
    for (i = 0; cfg[i] && i < 32; i++) want[i] = tolower((unsigned char)cfg[i]);
    want[i] = 0;
    for (int k = 0; k < cnt; k++) {
        char low[33];
        size_t j;
        for (j = 0; recs[k].ssid[j] && j < 32; j++) low[j] = tolower(recs[k].ssid[j]);
        low[j] = 0;
        if (strstr(low, want)) {
            strncpy(out, (char *)recs[k].ssid, n);
            return true;
        }
    }
    return false;
}

static void net_task(void *arg)
{
    for (;;) {
        if (!net_ready()) {
            char ssid[33] = "";
            if (pick_ssid(ssid, sizeof(ssid))) {
                wifi_config_t wc = { 0 };
                strncpy((char *)wc.sta.ssid, ssid, sizeof(wc.sta.ssid));
                settings_get("pass", (char *)wc.sta.password, sizeof(wc.sta.password));
                esp_wifi_set_config(WIFI_IF_STA, &wc);
                ESP_LOGI(TAG, "Connecting Wi-Fi '%s'", ssid);
                esp_wifi_connect();
                if (!(xEventGroupWaitBits(s_ev, GOT_IP, pdFALSE, pdTRUE, pdMS_TO_TICKS(15000)) & GOT_IP)) {
                    ESP_LOGW(TAG, "Wi-Fi connect timeout");
                    esp_wifi_disconnect();
                } else {
                    static bool web_on;
                    if (!web_on) { web_on = true; web_start(); }
                }
            } else {
                ESP_LOGW(TAG, "Wi-Fi SSID not found/not set (use serial: wifi <ssid> <pass>)");
                vTaskDelay(pdMS_TO_TICKS(8000));
            }
        }
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
}

void net_start(void)
{
    s_ev = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(sta, "cyd-gemini");
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_ev, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_ev, NULL);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    xTaskCreatePinnedToCore(net_task, "net", 4096, NULL, 4, NULL, 0);
}
