/*
 * cyd_fwstore — tầng 2 (dịch vụ), phụ thuộc cyd_sys. KHÔNG LVGL.
 * Kho firmware trên thẻ SD (/sd/fw/<tên>.bin) và phân vùng ota_0:
 *  - liệt kê, kiểm tra tên
 *  - SHA256 của image trong ota_0 (tính nền 1 lần, cache; cập nhật sau khi nạp)
 *    so với SHA256 gắn ở 32 byte cuối file .bin (ESP-IDF hash_appended) -> "đã nạp sẵn"
 *  - nạp file -> ota_0 (đọc SD song song với ghi flash, esp_ota_end kiểm tra image)
 *  - nhận file mới an toàn: ghi <tên>.tmp, kiểm CRC32 (= zlib.crc32), rồi rename
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "cyd_sys.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CYD_FW_DIR CYD_SD_MOUNT "/fw"

/* Tên hợp lệ: <tên>.bin, 5..63 ký tự, không '/', không bắt đầu bằng '.' */
bool cyd_fw_name_ok(const char *name);

/* Gọi cb cho mỗi /sd/fw/<tên>.bin. Trả số file, -1 nếu không có SD. */
typedef void (*cyd_fw_each_cb)(const char *name, long size, void *ctx);
int cyd_fw_list(cyd_fw_each_cb cb, void *ctx);

/* Tính SHA256 ota_0 trong task nền; done (có thể NULL) được gọi từ task đó khi xong. */
void cyd_fw_ota0_sha_start(void (*done)(void *ctx), void *ctx);
bool cyd_fw_ota0_sha_ready(void);
/* Chờ SHA ota_0 tính xong (tự khởi động nếu chưa), tối đa timeout_ms. Trả true nếu có SHA. */
bool cyd_fw_ota0_sha_wait(int timeout_ms);
/* true nếu SHA gắn trong file trùng image ota_0. false nếu SHA ota_0 chưa tính xong. */
bool cyd_fw_is_loaded(const char *name);

/* Nạp /sd/fw/<name> vào ota_0 (chặn). progress(pct) gọi khi % đổi. Không tự boot. */
typedef void (*cyd_fw_progress_cb)(int pct, void *ctx);
esp_err_t cyd_fw_flash(const char *name, cyd_fw_progress_cb progress, void *ctx);

/* Nhận file vào kho. begin: ESP_ERR_INVALID_STATE (không SD), ESP_ERR_INVALID_ARG (tên/size),
 * ESP_FAIL (không mở được). end: ESP_ERR_INVALID_CRC, ESP_FAIL (rename). end/abort giải phóng rx. */
typedef struct cyd_fw_rx cyd_fw_rx_t;
esp_err_t cyd_fw_rx_begin(cyd_fw_rx_t **rx, const char *name, long size);
esp_err_t cyd_fw_rx_write(cyd_fw_rx_t *rx, const void *data, size_t n);
esp_err_t cyd_fw_rx_end(cyd_fw_rx_t *rx, uint32_t crc_want);
void cyd_fw_rx_abort(cyd_fw_rx_t *rx);

/* CRC32 giống zlib.crc32 (ROM nếu tự kiểm khớp vector chuẩn, không thì bảng) */
uint32_t cyd_crc32(uint32_t crc, const void *data, size_t n);

#ifdef __cplusplus
}
#endif
