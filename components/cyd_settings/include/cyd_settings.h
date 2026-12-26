/*
 * cyd_settings — cài đặt NVS theo namespace (mỗi tool một namespace, vd "gemini"). KHÔNG LVGL.
 * Tránh bẫy bộ đệm nhỏ: nvs_get_str lỗi INVALID_LENGTH nếu buffer < độ dài chuỗi lưu; ở đây đọc
 * luôn thành công và cắt cho vừa, chuỗi luôn kết thúc NUL. NVS đã init bởi cyd_init()/cyd_sys.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

bool cyd_set_has(const char *ns, const char *key);                         /* có khoá và khác rỗng */
bool cyd_set_get(const char *ns, const char *key, char *out, size_t n);   /* true nếu có; out="" nếu không */
esp_err_t cyd_set_put(const char *ns, const char *key, const char *val);  /* NULL hoặc "" = xoá khoá */
int32_t cyd_set_get_i(const char *ns, const char *key, int32_t def);
esp_err_t cyd_set_put_i(const char *ns, const char *key, int32_t val);
bool cyd_set_get_blob(const char *ns, const char *key, void *out, size_t len);   /* true nếu đúng len byte */
esp_err_t cyd_set_put_blob(const char *ns, const char *key, const void *data, size_t len);

/* Lệnh dòng chung cho serial / hook cb.line của cyd_link: "set <k> <v...>", "get <k>", "del <k>", "has <k>".
 * Khoá tên key/pass/password/token được che khi "get". In kết quả bằng printf, dòng bắt đầu "CFG ".
 * Trả true nếu dòng là lệnh của helper (đã xử lý). */
bool cyd_set_cmd(const char *ns, const char *line);

#ifdef __cplusplus
}
#endif
