/* tune: sinh âm thanh (giai điệu dựng sẵn) + đọc WAV PCM. Không phụ thuộc ESP-IDF. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define TUNE_RATE 16000
#define TUNE_COUNT 3
extern const char *const TUNE_NAMES[TUNE_COUNT];

typedef struct {
    int tune;
    size_t idx;             /* nốt hiện tại */
    uint32_t pos, len, on;  /* mẫu trong nốt; on: phần có tiếng */
    uint32_t phase, step;
} tune_t;

void tune_start(tune_t *t, int tune);
void tune_gen(tune_t *t, int16_t *out, size_t n); /* mono TUNE_RATE, tự lặp lại */

typedef struct {
    uint32_t rate, data_off, data_len, pos;
    uint8_t ch, bytes; /* 1-2 kênh, 1-2 byte/mẫu */
} wav_t;

bool wav_open(FILE *f, wav_t *w);                      /* false nếu không phải PCM 8/16 bit, 8-48 kHz */
size_t wav_read(FILE *f, wav_t *w, int16_t *out, size_t n); /* mono; 0 = hết (tua lại bằng wav_rewind) */
bool wav_rewind(FILE *f, wav_t *w);
