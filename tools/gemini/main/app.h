#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cyd_net.h"

#define NS "gemini"          /* namespace cyd_settings */
#define AUDIO_RATE 12000

/* gemini.c */
void gemini_start(void);
bool gemini_ask(const char *q);       /* false nếu đang bận */
const char *gemini_status(void);      /* chuỗi ngắn, tiếng Anh */
bool gemini_busy(void);
/* Chép câu trả lời hiện tại; trả về số thứ tự thay đổi (tăng mỗi khi có chữ mới) */
uint32_t gemini_answer(char *out, size_t n);

/* cmds.c: lệnh dòng (serial UART0 qua cyd_link cb.line) */
void cmds_line(const char *line, void *ctx);

/* gemini_web.c: phần web riêng (trạng thái, form hỏi, trường key/model) */
cyd_net_cfg_t gemini_web_cfg(void);
