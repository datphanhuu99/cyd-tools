/*
 * cyd_audio — loa CYD: I2S built-in DAC, chỉ kênh DAC2 = GPIO26 (ampli loa). KHÔNG LVGL.
 * GPIO25 (DAC1) là CLK cảm ứng: driver này không bật DAC1 và trả GPIO25 cho touch sau khi phát
 * (cyd_tp_pin_restore() của cyd_bsp).
 * Phát luồng: PCM 8-bit unsigned mono (0x80 = im lặng) đẩy vào vòng đệm RAM; task phát bắt đầu khi đã có
 * ~400 ms âm thanh (hoặc khi hết dữ liệu), hụt dữ liệu thì phát im lặng rồi tiếp tục. Vòng đệm cấp phát ở
 * mẫu đầu tiên (sau bắt tay TLS) và co lại nếu thiếu RAM; không đủ thì bỏ tiếng (chữ vẫn có).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void cyd_audio_stream_begin(int rate);                    /* bắt đầu một lượt (chưa cấp phát gì) */
void cyd_audio_stream_put(const uint8_t *p, size_t n);    /* chặn nếu vòng đệm đầy (tối đa vài giây) */
void cyd_audio_stream_end(void);                          /* hết dữ liệu: task phát xả nốt rồi tự dừng */
bool cyd_audio_playing(void);                             /* đã bắt đầu phát ra loa */
bool cyd_audio_wait_done(int timeout_ms);                 /* chờ phát xong (true nếu xong / không có gì phát) */
size_t cyd_audio_samples(void);                           /* số mẫu đã nhận trong lượt này */
uint32_t cyd_audio_underruns(void);                       /* số lần hụt dữ liệu lúc phát */

#ifdef __cplusplus
}
#endif
