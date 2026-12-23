/*
 * cyd.h — header gộp cho tool: cyd_bsp (phần cứng) + cyd_sys (SD/config/log/boot) + cyd_ui (LVGL).
 * cyd_init() = khởi tạo đủ cả ba theo đúng thứ tự (màn reset song song với mount SD).
 * Firmware store / USB link là component riêng (cyd_fwstore, cyd_link), include khi cần.
 */
#pragma once
#include "cyd_bsp.h"
#include "cyd_sys.h"
#include "cyd_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

/* tool_name: "launcher" cho launcher, tên ngắn (vd "comm") cho tool. */
esp_err_t cyd_init(const char *tool_name);

#ifdef __cplusplus
}
#endif
