/*
 * cyd_net — Wi-Fi cho tool: STA + SoftAP cấu hình (APSTA khi chưa có Wi-Fi/thiếu khoá), captive portal
 * DNS, trang web cài đặt dùng chung (tool đăng ký thêm trường, trang trạng thái, handler), và màn LVGL
 * chọn Wi-Fi (cyd_net_ui.c, dựa vào cyd_ui; lõi mạng không include LVGL).
 * Cài đặt lưu bằng cyd_settings trong namespace cfg->ns: "ssid", "pass", "ip", "gw", "mask" + trường của tool.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_http_server.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { char ssid[33]; int8_t rssi; } cyd_net_ap_t;
typedef esp_err_t (*cyd_web_emit_t)(void *ctx, const char *html);

/* Trường cài đặt riêng của tool, hiện trong form "Settings" của trang web. "-" = xoá. */
typedef struct {
    const char *key;          /* khoá cyd_settings */
    const char *label;
    const char *placeholder;
    bool secret;              /* input password, không hiện lại giá trị */
} cyd_web_field_t;

typedef struct {
    const char *ns;           /* namespace cyd_settings */
    const char *hostname;     /* "cyd-gemini" (DHCP + mDNS) */
    const char *ap_ssid;      /* AP mở khi cần cấu hình, vd "CYD-Gemini" */
    const char *title;        /* tiêu đề trang web */
    const char *need_key;     /* thiếu khoá này thì giữ AP để dán từ điện thoại (NULL = không cần) */
    const cyd_web_field_t *fields;
    int nfields;
    /* HTML thêm vào khối trạng thái (cũng là nội dung /st). Dùng cyd_web_escaped cho dữ liệu động. */
    esp_err_t (*status)(cyd_web_emit_t emit, void *ctx);
    /* HTML thêm sau form Wi-Fi (form riêng của tool). */
    esp_err_t (*forms)(cyd_web_emit_t emit, void *ctx);
    /* Gọi trước khi lưu một trường: sửa val tại chỗ (vd "auto" -> ""), trả false để bỏ qua. NULL được. */
    bool (*on_field)(const char *key, char *val, size_t cap);
} cyd_net_cfg_t;

esp_err_t cyd_net_start(const cyd_net_cfg_t *cfg);   /* khởi tạo Wi-Fi + task; cfg được chép lại */
bool cyd_net_ready(void);                            /* STA có IP */
void cyd_net_ip(char *out, size_t n);
const char *cyd_net_status(void);                    /* "No Wi-Fi saved" / "Connecting x" / "Wi-Fi failed" / "Wi-Fi OK <ip>" */
bool cyd_net_setup_needed(void);                     /* chưa có Wi-Fi hoặc nối hỏng */
bool cyd_net_ap_active(void);
int cyd_net_scan(cyd_net_ap_t *out, int max);        /* chặn ~2 s */
int cyd_net_scan_cached(cyd_net_ap_t *out, int max);
void cyd_net_free_scan(void);
void cyd_net_connect(const char *ssid, const char *pass);   /* lưu rồi nối */

/* ---- web ---- */
esp_err_t cyd_net_web_add(const httpd_uri_t *uri);   /* đăng ký handler riêng (chép lại) */
esp_err_t cyd_web_escaped(cyd_web_emit_t emit, void *ctx, const char *s);   /* escape HTML */
int cyd_web_read_body(httpd_req_t *r);               /* đọc body POST vào bộ đệm dùng chung (httpd tuần tự) */
bool cyd_web_field(const char *name, char *out, size_t n);   /* trường từ body, đã url-decode */
esp_err_t cyd_web_redirect(httpd_req_t *r, const char *to);

/* ---- màn LVGL chọn Wi-Fi (gọi dưới cyd_lock hoặc trong callback LVGL) ---- */
/* Ghi nhớ parent; màn chọn Wi-Fi được dựng khi mở và HUỶ khi đóng (không giữ RAM lúc không dùng). */
lv_obj_t *cyd_net_ui_create(lv_obj_t *parent);
/* get_kb: tool trả bàn phím (tạo nếu chưa có); on_close: gọi khi màn đóng (tool bố cục lại, huỷ bàn phím). */
void cyd_net_ui_bind_keyboard(lv_obj_t *(*get_kb)(void), lv_obj_t *ta_restore, void (*on_close)(void));
void cyd_net_ui_show(bool on);
lv_obj_t *cyd_net_ui_button(lv_obj_t *parent, int x, int y, int w, int h);   /* nút "WiFi" mở màn này */

#ifdef __cplusplus
}
#endif
