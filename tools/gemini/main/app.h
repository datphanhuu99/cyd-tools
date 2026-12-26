#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* settings.c: NVS namespace "gemini" (key, ssid, pass, model) */
void settings_get(const char *k, char *out, size_t n);
void settings_set(const char *k, const char *v);
void serial_start(void);

/* net.c */
void net_start(void);
bool net_ready(void);
void net_ip(char *out, size_t n);
void web_start(void);

/* gemini.c */
void gemini_start(void);
bool gemini_ask(const char *q);       /* false nếu đang bận */
void gemini_reset_model(void);
const char *gemini_status(void);      /* chuỗi ngắn, tiếng Anh */
bool gemini_busy(void);
/* Chép câu trả lời hiện tại; trả về số thứ tự thay đổi (tăng mỗi khi có chữ mới) */
uint32_t gemini_answer(char *out, size_t n);

/* audio.c: ghi PCM 8-bit unsigned 12 kHz vào SD (hoặc RAM), rồi phát ra DAC GPIO26 */
#define AUDIO_RATE 12000
void audio_rec_begin(void);
void audio_rec_put(const uint8_t *p, size_t n);
size_t audio_rec_end(void);
void audio_play(void);
