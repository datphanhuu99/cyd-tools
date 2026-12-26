/* Trang cài đặt + hỏi: http://cyd-gemini.local/ , http://<IP>/ hoặc http://192.168.4.1/ (AP CYD-Gemini).
 * Mọi URL lạ -> chuyển về / (captive portal, kèm DNS trong net.c). Bộ đệm lớn là static: httpd xử lý tuần tự. */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mdns.h"

#define TAG "web"
static char s_ans[3100];
static char s_body[1024];
static net_ap_t s_aps[20];
typedef esp_err_t (*emit_t)(void *ctx, const char *s);

static const char *HEAD =
    "<!doctype html><html><head><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'><title>CYD Gemini</title>"
    "<style>body{font-family:system-ui,sans-serif;max-width:440px;margin:16px auto;padding:0 14px;color:#222}"
    "h1{font-size:20px}h2{font-size:16px;margin:22px 0 0}label{display:block;margin:10px 0 3px;font-weight:600}"
    "input,textarea,select{width:100%;padding:9px;font-size:15px;box-sizing:border-box;border:1px solid #bbb;border-radius:6px}"
    "button{margin-top:12px;width:100%;padding:11px;font-size:16px;border:0;border-radius:6px;background:#1a73e8;color:#fff}"
    ".st{background:#f3f4f6;border-radius:6px;padding:10px;font-size:14px;line-height:1.5;white-space:pre-wrap}"
    ".h{font-size:12px;color:#666}</style></head><body><h1>CYD Gemini</h1>";

static esp_err_t send_escaped(emit_t em, void *cx, const char *s)
{
    char b[96];
    int n = 0;
    for (; *s; s++) {
        const char *rep = *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : *s == '&' ? "&amp;" : *s == '\'' ? "&#39;" : *s == '"' ? "&quot;" : NULL;
        if (n > (int)sizeof(b) - 8) { b[n] = 0; if (em(cx, b) != ESP_OK) return ESP_FAIL; n = 0; }
        if (rep) { strcpy(b + n, rep); n += strlen(rep); }
        else b[n++] = *s;
    }
    b[n] = 0;
    return em(cx, b);
}

#define E(x) do { if ((x) != ESP_OK) return ESP_FAIL; } while (0)

static esp_err_t status_block(emit_t em, void *cx)
{
    char k[8], ssid[33], m[96], ip[16], b[400];
    settings_get("key", k, sizeof(k));
    settings_get("ssid", ssid, sizeof(ssid));
    settings_get("model", m, sizeof(m));
    net_ip(ip, sizeof(ip));
    snprintf(b, sizeof(b), "Status: <b>%s</b><br>Wi-Fi: <b>%s</b> (saved: ", gemini_status(), net_status());
    E(em(cx, b));
    E(send_escaped(em, cx, ssid));
    snprintf(b, sizeof(b), ")<br>IP: <b>%s</b>%s<br>API key: %s<br>Model: %s<br>Free heap: %u (min %u)<br><br>Answer:\n",
             ip, net_ready() ? " (open http://this-ip/ from your home Wi-Fi)" : "", *k ? "set" : "<b>missing</b>",
             *m ? m : "(auto)", (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size());
    E(em(cx, b));
    gemini_answer(s_ans, sizeof(s_ans));
    return send_escaped(em, cx, s_ans);
}

static esp_err_t render_page(emit_t em, void *cx)
{
    char b[200], v[40];
    E(em(cx, HEAD));
    E(em(cx, "<div class=st id=st>"));
    E(status_block(em, cx));
    E(em(cx, "</div><h2>Wi-Fi</h2><form method=post action=/wifi><label>Network "
             "<a href=/rescan>rescan</a></label><select name=sel><option value=''>- choose -</option>"));
    int n = net_scan_cached(s_aps, 20);
    for (int i = 0; i < n; i++) {
        E(em(cx, "<option value=\""));
        E(send_escaped(em, cx, s_aps[i].ssid));
        E(em(cx, "\">"));
        E(send_escaped(em, cx, s_aps[i].ssid));
        snprintf(b, sizeof(b), " (%d dBm)</option>", s_aps[i].rssi);
        E(em(cx, b));
    }
    E(em(cx, "</select><label>or type SSID</label><input name=ssid autocomplete=off autocapitalize=none>"
             "<label>Password</label><input name=pass type=password autocomplete=off>"
             "<label>Static IP (optional, empty = DHCP)</label>"));
    const char *keys[3] = { "ip", "gw", "mask" }, *ph[3] = { "IP e.g. 192.168.1.50", "Gateway e.g. 192.168.1.1", "Netmask e.g. 255.255.255.0" };
    for (int i = 0; i < 3; i++) {
        settings_get(keys[i], v, sizeof(v));
        snprintf(b, sizeof(b), "<input name=%s placeholder='%s' value='", keys[i], ph[i]);
        E(em(cx, b));
        E(send_escaped(em, cx, v));
        E(em(cx, "' style='margin-top:6px'>"));
    }
    E(em(cx, "<button>Save &amp; connect</button></form>"
             "<h2>Gemini API key</h2><form method=post action=/save><label>API key</label>"
             "<input name=key type=password autocomplete=off placeholder='AIza... (empty = keep, - = clear)'>"
             "<label>Model</label><input name=model placeholder='auto'><button>Save key</button></form>"
             "<h2>Ask Gemini</h2><form method=post action=/ask><textarea name=q rows=3></textarea><button>Ask</button></form>"
             "<script>setInterval(()=>fetch('/st').then(r=>r.text()).then(t=>{document.getElementById('st').innerHTML=t}).catch(()=>{}),2500)</script>"
             "</body></html>"));
    return ESP_OK;
}

static esp_err_t emit_http(void *cx, const char *s) { return *s ? httpd_resp_sendstr_chunk((httpd_req_t *)cx, s) : ESP_OK; }

static esp_err_t finish(httpd_req_t *r, esp_err_t e)
{
    if (e != ESP_OK) { ESP_LOGW(TAG, "send failed"); httpd_resp_send_chunk(r, NULL, 0); return ESP_FAIL; }
    return httpd_resp_sendstr_chunk(r, NULL);
}

static esp_err_t st_get(httpd_req_t *r)
{
    httpd_resp_set_type(r, "text/html; charset=utf-8");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    return finish(r, status_block(emit_http, r));
}

static esp_err_t page_get(httpd_req_t *r)
{
    httpd_resp_set_type(r, "text/html; charset=utf-8");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    return finish(r, render_page(emit_http, r));
}

/* kiểm thử: in cả trang ra serial để đối chiếu (lệnh "page") */
static size_t s_dump_len;
static esp_err_t emit_dump(void *cx, const char *s)
{
    s_dump_len += strlen(s);
    fputs(s, stdout);
    return ESP_OK;
}
void web_dump_page(void)
{
    s_dump_len = 0;
    printf("\nPAGE-BEGIN\n");
    render_page(emit_dump, NULL);
    printf("\nPAGE-END len=%u\n", (unsigned)s_dump_len);
}

static void url_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '+') *o++ = ' ';
        else if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char h[3] = { s[1], s[2], 0 };
            *o++ = (char)strtol(h, NULL, 16);
            s += 2;
        } else *o++ = *s;
    }
    *o = 0;
}

static bool field(const char *body, const char *k, char *out, size_t n)
{
    if (httpd_query_key_value(body, k, out, n) != ESP_OK) { out[0] = 0; return false; }
    url_decode(out);
    return true;
}

static void trim(char *s)
{
    char *p = s;
    while (*p == ' ') p++;
    memmove(s, p, strlen(p) + 1);
    for (int i = (int)strlen(s) - 1; i >= 0 && s[i] == ' '; i--) s[i] = 0;
}

static int read_body(httpd_req_t *r)
{
    int max = sizeof(s_body), len = r->content_len < max - 1 ? r->content_len : max - 1, got = 0;
    while (got < len) {
        int n = httpd_req_recv(r, s_body + got, len - got);
        if (n <= 0) return -1;
        got += n;
    }
    s_body[got] = 0;
    return got;
}

static esp_err_t redirect(httpd_req_t *r, const char *to)
{
    httpd_resp_set_status(r, "303 See Other");
    httpd_resp_set_hdr(r, "Location", to);
    return httpd_resp_send(r, NULL, 0);
}

static esp_err_t rescan_get(httpd_req_t *r)
{
    net_scan(s_aps, 20);
    return redirect(r, "/");
}

static esp_err_t ask_post(httpd_req_t *r)
{
    static char q[400];
    if (read_body(r) < 0) return ESP_FAIL;
    if (field(s_body, "q", q, sizeof(q))) { trim(q); if (*q) gemini_ask(q); }
    return redirect(r, "/");
}

static esp_err_t wifi_post(httpd_req_t *r)
{
    static char ssid[200], sel[200], pass[200], v[40];
    if (read_body(r) < 0) return ESP_FAIL;
    field(s_body, "ssid", ssid, sizeof(ssid));
    field(s_body, "sel", sel, sizeof(sel));
    field(s_body, "pass", pass, sizeof(pass));
    trim(ssid);
    if (!*ssid) strcpy(ssid, sel);
    const char *keys[3] = { "ip", "gw", "mask" };
    for (int i = 0; i < 3; i++) {
        field(s_body, keys[i], v, sizeof(v));
        trim(v);
        settings_set(keys[i], v);
    }
    ESP_LOGI(TAG, "wifi form: ssid '%s'", ssid);
    if (*ssid) net_connect(ssid, pass);
    else { char s[33], p[65]; settings_get("ssid", s, sizeof(s)); settings_get("pass", p, sizeof(p)); if (*s) net_connect(s, p); }
    return redirect(r, "/");
}

static esp_err_t save_post(httpd_req_t *r)
{
    static char v[200];
    if (read_body(r) < 0) return ESP_FAIL;
    if (field(s_body, "key", v, sizeof(v))) {
        trim(v);
        if (*v) { settings_set("key", strcmp(v, "-") ? v : ""); settings_set("model", ""); }
    }
    if (field(s_body, "model", v, sizeof(v))) {
        trim(v);
        if (*v) settings_set("model", strcmp(v, "auto") ? v : "");
    }
    return redirect(r, "/");
}

/* captive portal: URL lạ (generate_204, hotspot-detect.html, ...) -> trang chính */
static esp_err_t not_found(httpd_req_t *r, httpd_err_code_t e)
{
    httpd_resp_set_status(r, "302 Found");
    httpd_resp_set_hdr(r, "Location", net_ap_active() ? "http://192.168.4.1/" : "/");
    return httpd_resp_send(r, "Redirecting", HTTPD_RESP_USE_STRLEN);
}

void web_start(void)
{
    static bool on;
    if (on) return;
    on = true;
    httpd_config_t c = HTTPD_DEFAULT_CONFIG();
    c.stack_size = 8192;
    c.max_open_sockets = 4;
    c.lru_purge_enable = true;
    httpd_handle_t h;
    if (httpd_start(&h, &c) != ESP_OK) { ESP_LOGE(TAG, "httpd start failed"); on = false; return; }
    const httpd_uri_t u[] = {
        { .uri = "/", .method = HTTP_GET, .handler = page_get },
        { .uri = "/rescan", .method = HTTP_GET, .handler = rescan_get },
        { .uri = "/st", .method = HTTP_GET, .handler = st_get },
        { .uri = "/ask", .method = HTTP_POST, .handler = ask_post },
        { .uri = "/wifi", .method = HTTP_POST, .handler = wifi_post },
        { .uri = "/save", .method = HTTP_POST, .handler = save_post },
    };
    for (size_t i = 0; i < sizeof(u) / sizeof(u[0]); i++) httpd_register_uri_handler(h, &u[i]);
    httpd_register_err_handler(h, HTTPD_404_NOT_FOUND, not_found);
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set("cyd-gemini");
        mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    }
    ESP_LOGI(TAG, "Web: http://cyd-gemini.local/");
}
