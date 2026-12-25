/* music: phát nhạc nền ra loa của CYD (cổng SPEAK, IO26 = DAC2) qua I2S0. */
#pragma once
#include <stdbool.h>
void music_init(void);
/* wav != NULL: file WAV (lỗi thì dùng giai điệu tune); volume 0-10; lặp tới khi music_stop() */
void music_play(const char *wav, int tune, int volume);
void music_stop(void);
bool music_playing(void);
