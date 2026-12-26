/*
 * cyd_audio — loa CYD: I2S built-in DAC, chỉ kênh DAC2 = GPIO26 (ampli loa). KHÔNG LVGL.
 * GPIO25 (DAC1) là CLK cảm ứng: driver này không bật DAC1 và trả GPIO25 cho touch sau khi phát
 * (cyd_tp_pin_restore() của cyd_bsp). Âm thanh là PCM 8-bit unsigned mono, ghi tạm (spool) vào file
 * trên SD (nếu có thẻ) hoặc RAM (tối đa CYD_AUDIO_RAM_MAX, cấp phát ở mẫu đầu tiên để không chiếm
 * RAM lúc bắt tay TLS), rồi phát một lần.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CYD_AUDIO_RAM_MAX (48 * 1024)

/* spool_path: file trên SD (NULL = "/sd/audio.pcm"). Không có SD -> RAM. */
void cyd_audio_rec_begin(const char *spool_path);
void cyd_audio_rec_put(const uint8_t *p, size_t n);   /* 8-bit unsigned (0x80 = im lặng) */
size_t cyd_audio_rec_end(void);                       /* số mẫu đã ghi */
/* Phát bản ghi cuối với tốc độ lấy mẫu rate (Hz); chặn tới khi phát xong, rồi giải phóng RAM. */
void cyd_audio_play(int rate);

#ifdef __cplusplus
}
#endif
