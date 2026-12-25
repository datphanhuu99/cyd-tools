#include "net.h"
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define RESYNC_MS (6 * 3600 * 1000) /* thạch anh ESP32 lệch ~1 s/ngày */
#define RETRY_MS (5 * 60 * 1000)
#define EV_IP BIT0
#define EV_DOWN BIT1
#define RQ_SYNC BIT0
#define RQ_SCAN BIT1

static const char *TAG = "net";
static EventGroupHandle_t s_ev;
static TaskHandle_t s_task;
static SemaphoreHandle_t s_mx;
static char s_ssid[33], s_pass[65], s_ntp[48], s_found[512];
static bool s_found_new;
static volatile net_state_t s_state = NET_NOCFG;
static volatile bool s_valid;

net_state_t net_state(void) { return s_state; }
bool net_time_valid(void) { return s_valid; }

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) xEventGroupSetBits(s_ev, EV_IP);
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) xEventGroupSetBits(s_ev, EV_DOWN);
}

static bool wifi_up(void)
{
    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t e = esp_wifi_init(&ic);
    if (e == ESP_OK) {
        esp_wifi_set_storage(WIFI_STORAGE_RAM); /* mật khẩu do app tự lưu */
        esp_wifi_set_mode(WIFI_MODE_STA);
        e = esp_wifi_start();
        if (e != ESP_OK) esp_wifi_deinit();
    }
    if (e != ESP_OK) ESP_LOGE(TAG, "wifi: %s", esp_err_to_name(e));
    return e == ESP_OK;
}

static void wifi_down(void)
{
    esp_wifi_disconnect();
    esp_wifi_stop();
    esp_wifi_deinit();
}

static void do_scan(void)
{
    char out[sizeof s_found] = "";
    s_state = NET_SCAN;
    if (wifi_up()) {
        uint16_t n = 16;
        wifi_ap_record_t *ap = calloc(n, sizeof *ap);
        if (ap && esp_wifi_scan_start(NULL, true) == ESP_OK && esp_wifi_scan_get_ap_records(&n, ap) == ESP_OK) {
            for (int i = 0; i < n; i++) { /* đã xếp theo sóng mạnh; bỏ mạng ẩn + trùng tên */
                const char *s = (char *)ap[i].ssid;
                bool dup = !s[0];
                for (int j = 0; j < i && !dup; j++) dup = !strcmp(s, (char *)ap[j].ssid);
                if (dup || strlen(out) + strlen(s) + 2 > sizeof out) continue;
                if (out[0]) strcat(out, "\n");
                strcat(out, s);
            }
        }
        free(ap);
        wifi_down();
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    strlcpy(s_found, out, sizeof s_found);
    s_found_new = true;
    xSemaphoreGive(s_mx);
}

static net_state_t do_sync(void)
{
    wifi_config_t wc = {0};
    xSemaphoreTake(s_mx, portMAX_DELAY);
    /* ssid/password không bắt buộc có '\0' khi dài tối đa */
    memcpy(wc.sta.ssid, s_ssid, strnlen(s_ssid, sizeof wc.sta.ssid));
    memcpy(wc.sta.password, s_pass, strnlen(s_pass, sizeof wc.sta.password));
    xSemaphoreGive(s_mx);
    s_state = NET_CONNECT;
    if (!wifi_up()) return NET_ERR_WIFI;
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    net_state_t r = NET_ERR_WIFI;
    for (int i = 0; i < 3; i++) {
        xEventGroupClearBits(s_ev, EV_IP | EV_DOWN);
        esp_wifi_connect();
        EventBits_t b = xEventGroupWaitBits(s_ev, EV_IP | EV_DOWN, pdFALSE, pdFALSE, pdMS_TO_TICKS(12000));
        if (b & EV_IP) {
            r = NET_ERR_NTP;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    if (r == NET_ERR_NTP) {
        s_state = NET_NTP;
        sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
        sntp_setoperatingmode(SNTP_OPMODE_POLL);
        sntp_setservername(0, s_ntp);
        sntp_init();
        for (int i = 0; i < 150 && r != NET_OK; i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
            if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) r = NET_OK;
        }
        sntp_stop();
    }
    wifi_down();
    return r;
}

static void net_task(void *arg)
{
    TickType_t wait = portMAX_DELAY;
    for (;;) {
        uint32_t rq = 0;
        xTaskNotifyWait(0, UINT32_MAX, &rq, wait);
        net_state_t before = s_state;
        if (rq & RQ_SCAN) {
            do_scan();
            s_state = before;
        }
        /* hết giờ chờ (rq == 0) hoặc có yêu cầu -> lấy giờ */
        if (rq == 0 || (rq & RQ_SYNC)) {
            net_state_t r = s_ssid[0] ? do_sync() : NET_NOCFG;
            if (r == NET_OK) s_valid = true;
            s_state = r;
            ESP_LOGI(TAG, "dong bo: %d, heap %u", r, (unsigned)esp_get_free_heap_size());
        }
        wait = s_state == NET_NOCFG ? portMAX_DELAY : pdMS_TO_TICKS(s_state == NET_OK ? RESYNC_MS : RETRY_MS);
    }
}

void net_init(const char *tz, const char *ntp)
{
    setenv("TZ", tz, 1);
    tzset();
    strlcpy(s_ntp, ntp, sizeof s_ntp);
    s_ev = xEventGroupCreate();
    s_mx = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    xTaskCreatePinnedToCore(net_task, "net", 5120, NULL, 4, &s_task, 0);
}

void net_set_wifi(const char *ssid, const char *pass)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    strlcpy(s_ssid, ssid, sizeof s_ssid);
    strlcpy(s_pass, pass, sizeof s_pass);
    xSemaphoreGive(s_mx);
    xTaskNotify(s_task, RQ_SYNC, eSetBits);
}

void net_scan(void) { xTaskNotify(s_task, RQ_SCAN, eSetBits); }

bool net_scan_result(char *out, size_t size)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool r = s_found_new;
    s_found_new = false;
    if (r) strlcpy(out, s_found, size);
    xSemaphoreGive(s_mx);
    return r;
}
