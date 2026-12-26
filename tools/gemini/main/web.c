/* Trang cài đặt + hỏi: http://cyd-gemini.local/ hoặc http://<IP>/ */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "mdns.h"

#define TAG "web"
static char s_ans[3100];

static const char *HEAD =
    "<!doctype html><html><head><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'><title>CYD Gemini</title>"
    "<style>body{font-family:system-ui,sans-serif;max-width:440px;margin:20px auto;padding:0 14px;color:#222}"
    "h1{font-size:20px}label{display:block;margin:12px 0 4px;font-weight:600}"
    "input,textarea{width:100%;padding:9px;font-size:15px;box-sizing:border-box;border:1px solid #bbb;border-radius:6px}"
    "button{margin-top:12px;width:100%;padding:10px;font-size:16px;border:0;border-radius:6px;background:#1a73e8;color:#fff}"
    ".st{background:#f3f4f6;border-radius:6px;padding:10px;font-size:14px;line-height:1.5;white-space:pre-wrap}</style></head>"
    "<body><h1>CYD Gemini</h1>";

static void send_escaped(httpd_req_t *r, const char *s)
{
    char b[96];
    int n = 0;
    for (; *s; s++) {
        const char *rep = *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : *s == '&' ? "&amp;" : NULL;
        if (n > (int)sizeof(b) - 8) { b[n] = 0; httpd_resp_sendstr_chunk(r, b); n = 0; }
        if (rep) { strcpy(b + n, rep); n += strlen(rep); }
        else b[n++] = *s;
    }
    b[n] = 0;
    httpd_resp_sendstr_chunk(r, b);
}

static void status_block(httpd_req_t *r)
{
    char k[64], ssid[33], m[96], ip[16], b[300];
    settings_get("key", k, sizeof(k));
    settings_get("ssid", ssid, sizeof(ssid));
    settings_get("model", m, sizeof(m));
    net_ip(ip, sizeof(ip));
    snprintf(b, sizeof(b), "Status: <b>%s</b><br>Wi-Fi: %s (%s) - %s<br>API key: %s<br>Model: %s<br>Free heap: %u (min %u)<br><br>Answer:\n",
             gemini_status(), ssid, ip, net_status(), *k ? "set" : "missing", *m ? m : "(auto)",
             (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size());
    httpd_resp_sendstr_chunk(r, b);
    gemini_answer(s_ans, sizeof(s_ans));
    send_escaped(r, s_ans);
}

static esp_err_t st_get(httpd_req_t *r)
{
    httpd_resp_set_type(r, "text/html; charset=utf-8");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    status_block(r);
    return httpd_resp_sendstr_chunk(r, NULL);
}

static esp_err_t page_get(httpd_req_t *r)
{
    httpd_resp_set_type(r, "text/html; charset=utf-8");
    httpd_resp_sendstr_chunk(r, HEAD);
    httpd_resp_sendstr_chunk(r, "<div class=st id=st>");
    status_block(r);
    httpd_resp_sendstr_chunk(r,
        "</div><form method=post action=/ask><label>Ask Gemini</label><textarea name=q rows=3></textarea>"
        "<button>Ask</button></form>"
        "<form method=post action=/save><label>Gemini API key</label>"
        "<input name=key type=password autocomplete=off placeholder='AIza... (empty = keep, - = clear)'>"
        "<label>Model</label><input name=model placeholder='auto'>"
        "<label>Wi-Fi (2.4 GHz) <a href=/rescan>rescan</a></label><input name=ssid list=ap placeholder='empty = keep'><datalist id=ap>");
    {
        net_ap_t l[20];
        int n = net_scan_cached(l, 20);
        for (int i = 0; i < n; i++) {
            httpd_resp_sendstr_chunk(r, "<option value=\"");
            send_escaped(r, l[i].ssid);
            httpd_resp_sendstr_chunk(r, "\">");
        }
    }
    httpd_resp_sendstr_chunk(r,
        "</datalist>"
        "<input name=pass type=password placeholder='password' style='margin-top:6px'>"
        "<button>Save</button></form>"
        "<script>setInterval(()=>fetch('/st').then(r=>r.text()).then(t=>{document.getElementById('st').innerHTML=t}).catch(()=>{}),2500)</script>"
        "</body></html>");
    return httpd_resp_sendstr_chunk(r, NULL);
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
    if (httpd_query_key_value(body, k, out, n) != ESP_OK) return false;
    url_decode(out);
    char *s = out;
    while (*s == ' ') s++;
    memmove(out, s, strlen(s) + 1);
    for (int i = (int)strlen(out) - 1; i >= 0 && out[i] == ' '; i--) out[i] = 0;
    return true;
}

static int read_body(httpd_req_t *r, char *body, int max)
{
    int len = r->content_len < max - 1 ? r->content_len : max - 1, got = 0;
    while (got < len) {
        int n = httpd_req_recv(r, body + got, len - got);
        if (n <= 0) return -1;
        got += n;
    }
    body[got] = 0;
    return got;
}

static esp_err_t redirect(httpd_req_t *r)
{
    httpd_resp_set_status(r, "303 See Other");
    httpd_resp_set_hdr(r, "Location", "/");
    return httpd_resp_send(r, NULL, 0);
}

static esp_err_t rescan_get(httpd_req_t *r)
{
    net_ap_t l[20];
    net_scan(l, 20);
    return redirect(r);
}

static esp_err_t ask_post(httpd_req_t *r)
{
    static char body[700];
    char q[300];
    if (read_body(r, body, sizeof(body)) < 0) return ESP_FAIL;
    if (field(body, "q", q, sizeof(q)) && *q) gemini_ask(q);
    return redirect(r);
}

static esp_err_t save_post(httpd_req_t *r)
{
    char body[512], v[100];
    if (read_body(r, body, sizeof(body)) < 0) return ESP_FAIL;
    if (field(body, "key", v, sizeof(v)) && *v) {
        settings_set("key", strcmp(v, "-") ? v : "");
        settings_set("model", "");
    }
    if (field(body, "model", v, sizeof(v)) && *v) settings_set("model", strcmp(v, "auto") ? v : "");
    if (field(body, "ssid", v, sizeof(v)) && *v) {
        char pass[70] = "";
        field(body, "pass", pass, sizeof(pass));
        net_connect(v, pass);
    }
    return redirect(r);
}

void web_start(void)
{
    static bool on;
    if (on) return;
    on = true;
    httpd_config_t c = HTTPD_DEFAULT_CONFIG();
    c.stack_size = 5120;
    c.max_open_sockets = 3;
    httpd_handle_t h;
    if (httpd_start(&h, &c) != ESP_OK) { ESP_LOGE(TAG, "httpd start failed"); on = false; return; }
    const httpd_uri_t u[] = {
        { .uri = "/", .method = HTTP_GET, .handler = page_get },
        { .uri = "/rescan", .method = HTTP_GET, .handler = rescan_get },
        { .uri = "/st", .method = HTTP_GET, .handler = st_get },
        { .uri = "/ask", .method = HTTP_POST, .handler = ask_post },
        { .uri = "/save", .method = HTTP_POST, .handler = save_post },
    };
    for (size_t i = 0; i < sizeof(u) / sizeof(u[0]); i++) httpd_register_uri_handler(h, &u[i]);
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set("cyd-gemini");
        mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    }
    ESP_LOGI(TAG, "Web: http://cyd-gemini.local/");
}
