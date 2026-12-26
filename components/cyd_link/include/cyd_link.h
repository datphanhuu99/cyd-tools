/*
 * cyd_link — tầng 3 (giao thức), phụ thuộc cyd_fwstore (+ cyd_sys). KHÔNG LVGL: app quyết định
 * hiển thị qua callback. Server dòng lệnh trên USB-serial (UART0), tương thích scripts/cyd-push.py:
 *   CYDPING                          -> PONG
 *   CYDBAUD <baud>                   -> OK, rồi đổi baud
 *   CYDLS                            -> F <tên> <size>[ *] ... END   (* = đang nằm trong ota_0)
 *   CYDPUT <tên.bin> <size> <crc32>  -> OK; mỗi khối 4096 B nhận đủ trả A; cuối DONE | ERR <lý do>
 *   CYDRUN <tên.bin>                 -> OK loaded | OK flash | ERR ...; app xử lý qua cb.run
 *   CYDBOOT                          -> OK, rồi về launcher (dùng được trong tool có bật link)
 * Dòng không nhận ra (tối đa CYD_LINK_LINE_MAX byte) chuyển cho cb.line nếu có, không thì bỏ qua; log ESP có thể xen vào, phía PC chỉ đọc các từ khoá trên.
 * Mọi tool nên bật link (PC luôn CYDPING/CYDBOOT được). Tool cần UART0 tạm thời (comm: cầu nối PC) gọi cyd_link_pause().
 */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* Trạng thái ngắn để app hiện lên màn ("Receiving x ...", "Received x"). Có thể NULL. */
    void (*status)(const char *msg, void *ctx);
    /* Kho /sd/fw vừa đổi (nhận xong file). Có thể NULL. */
    void (*changed)(void *ctx);
    /* CYDRUN: loaded = fw đã nằm trong ota_0 (chỉ cần boot), ngược lại app phải nạp rồi boot.
     * Đã trả lời PC trước khi gọi. NULL -> trả "ERR not launcher". */
    void (*run)(const char *name, bool loaded, void *ctx);
    void *ctx;
    /* Tên trả kèm PONG ("PONG <id>"), để PC biết app nào đang chạy. NULL -> "PONG" (launcher). */
    const char *id;
    /* Dòng không phải lệnh CYD* đã biết (vd "CYDSYS {...}" của sysmon). Gọi trong task link: chép
     * dữ liệu rồi trả về nhanh, đừng xử lý nặng ở đây. Có thể NULL. */
    void (*line)(const char *line, void *ctx);
} cyd_link_cfg_t;

#define CYD_LINK_LINE_MAX 1024

/* Cài driver UART0 + task xử lý, in "CYDL READY". cfg được chép lại. */
esp_err_t cyd_link_start(const cyd_link_cfg_t *cfg);

/* Tạm dừng đọc UART0 (tool cần UART0 cho việc khác, vd cầu nối PC của comm); chờ link nhả cổng. */
void cyd_link_pause(bool on);

#ifdef __cplusplus
}
#endif
