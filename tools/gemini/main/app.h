#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cyd_net.h"

#define NS "gemini"          /* namespace cyd_settings */
#define AUDIO_RATE 12000

/* gemini.c */
void gemini_start(void);
bool gemini_ask(const char *q);
void gemini_preconnect(void);        /* nối trước phiên Live (gọi khi người dùng bắt đầu gõ) */       /* false nếu đang bận */
const char *gemini_status(void);      /* chuỗi ngắn, tiếng Anh */
bool gemini_busy(void);
/* Bộ đệm câu trả lời DUY NHẤT (trong gemini.c), có khoá */
const char *gemini_answer_lock(uint32_t *seq);   /* nhớ gemini_answer_unlock() */
void gemini_answer_unlock(void);
size_t gemini_answer_part(size_t off, char *out, size_t n);
size_t gemini_answer_len(void);

/* cmds.c: lệnh dòng (serial UART0 qua cyd_link cb.line) */
void cmds_line(const char *line, void *ctx);

/* gemini_web.c: phần web riêng (trạng thái, form hỏi, trường key/model) */
cyd_net_cfg_t gemini_web_cfg(void);
