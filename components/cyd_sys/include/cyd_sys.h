/*
 * cyd_sys — tầng 1 (hệ thống), phụ thuộc cyd_bsp. KHÔNG LVGL.
 *  - NVS, mount thẻ SD (VSPI) tại /sd, /sd/config.json (cJSON), log /sd/<tool>/log/NNNN.txt
 *  - điều khiển boot: cyd_return_to_launcher(), đếm crash, giữ BOOT để thoát (chỉ tool)
 *  - tiện ích phân vùng ota_0
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_partition.h"
#include "cJSON.h"
#include "cyd_bsp.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CYD_SD_MOUNT "/sd"

/* NVS, (tool: huỷ rollback + kiểm tra crash/BOOT), SD, config, log.
 * tool_name: "launcher" cho launcher, tên ngắn (vd "comm") cho tool. */
esp_err_t cyd_sys_init(const char *tool_name);
const char *cyd_tool_name(void);
bool cyd_is_launcher(void);

bool cyd_sd_mounted(void);

/* Bảo vệ heap: kiểm trước cấp phát lớn (TLS, bộ đệm âm thanh...). Còn đủ khối liên tục need_largest + reserve
 * thì true; thiếu thì false, đặt cờ "low memory" (cyd_heap_low) và ghi log SD. Callback cấp phát lỗi của
 * heap_caps cũng đặt cờ này và in dòng "CYDHEAP alloc fail ..." ra UART0. */
bool cyd_heap_ok(size_t need_largest, size_t reserve);
bool cyd_heap_low(void);
void cyd_heap_clear(void);
uint32_t cyd_heap_fail_count(void);
/* Gốc /sd/config.json (NULL nếu không có). Không free. */
cJSON *cyd_config(void);
/* Đọc config: section "<tool>" rồi tới gốc. vd cyd_cfg_int("uart_baud", 115200) */
int cyd_cfg_int(const char *key, int def);
const char *cyd_cfg_str(const char *key, const char *def);

/* Log ra /sd/<tool>/log/<nnnn>.txt (file mới mỗi lần boot). Không có SD thì bỏ qua.
 * Lưu ý: launcher build với newlib nano -> không dùng %lld / %f trong format. */
void cyd_log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void cyd_log_write(const void *data, size_t len);
void cyd_log_flush(void);
const char *cyd_log_path(void); /* "" nếu chưa mở */

/* Đặt boot về factory (xoá otadata) rồi restart. Không trả về. */
void cyd_return_to_launcher(void) __attribute__((noreturn));

/* Phân vùng ota_0 (NULL nếu bảng phân vùng không có) */
const esp_partition_t *cyd_ota0(void);
/* Đặt boot = ota_0 rồi restart. Chỉ trả về khi lỗi. */
esp_err_t cyd_boot_ota0(void);

#ifdef __cplusplus
}
#endif
