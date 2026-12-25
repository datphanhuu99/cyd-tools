#include "music.h"
#include <string.h>
#include "driver/i2s.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tune.h"

#define N 256
static SemaphoreHandle_t s_go, s_mx;
static struct { char wav[64]; int tune, vol; } s_req;
static volatile bool s_play;
static volatile uint32_t s_gen; /* đổi khi có yêu cầu mới -> bài đang phát dừng */

static bool out_open(uint32_t rate)
{
    i2s_config_t c = {.mode = I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_DAC_BUILT_IN,
                      .sample_rate = rate,
                      .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
                      .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,
                      .communication_format = I2S_COMM_FORMAT_STAND_MSB,
                      .intr_alloc_flags = ESP_INTR_FLAG_LOWMED,
                      .dma_buf_count = 4,
                      .dma_buf_len = N,
                      .tx_desc_auto_clear = true};
    if (i2s_driver_install(I2S_NUM_0, &c, 0, NULL) != ESP_OK) return false;
    /* chỉ kênh trái = DAC2/IO26. KHÔNG bật kênh phải: DAC1/IO25 là chân CLK của cảm ứng */
    i2s_set_dac_mode(I2S_DAC_CHANNEL_LEFT_EN);
    return true;
}

static void out_write(const int16_t *m, size_t n, int vol)
{
    static uint16_t st[N * 2];
    for (size_t i = 0; i < n; i++) {
        /* tai nghe âm lượng theo bình phương; DAC nhận 8 bit cao, không dấu */
        int32_t s = (int32_t)m[i] * vol * vol / 100;
        st[2 * i] = st[2 * i + 1] = (uint16_t)(s + 32768);
    }
    size_t w;
    i2s_write(I2S_NUM_0, st, n * 4, &w, portMAX_DELAY);
}

static void out_ramp(bool up) /* 0 <-> mức giữa, tránh tiếng "bụp" */
{
    int16_t b[N];
    for (int i = 0; i < N; i++) b[i] = (int16_t)(-32768 + 32767 * (up ? i : N - 1 - i) / (N - 1));
    out_write(b, N, 10);
}

static void music_task(void *arg)
{
    static int16_t b[N];
    for (;;) {
        xSemaphoreTake(s_go, portMAX_DELAY);
        xSemaphoreTake(s_mx, portMAX_DELAY);
        typeof(s_req) q = s_req;
        uint32_t gen = s_gen;
        bool on = s_play;
        xSemaphoreGive(s_mx);
        if (!on) continue;
        wav_t w;
        FILE *f = q.wav[0] ? fopen(q.wav, "rb") : NULL;
        if (f && !wav_open(f, &w)) {
            ESP_LOGW("music", "WAV khong ho tro: %s", q.wav);
            fclose(f);
            f = NULL;
        }
        tune_t t;
        tune_start(&t, q.tune);
        if (out_open(f ? w.rate : TUNE_RATE)) {
            out_ramp(true);
            while (s_play && s_gen == gen) {
                size_t n = N;
                if (f) {
                    n = wav_read(f, &w, b, N);
                    if (!n && (w.pos == 0 || !wav_rewind(f, &w))) break; /* thẻ lỗi/bị rút */
                } else {
                    tune_gen(&t, b, N);
                }
                if (n) out_write(b, n, q.vol);
            }
            out_ramp(false);
            vTaskDelay(pdMS_TO_TICKS(100)); /* phát nốt phần còn trong DMA */
            i2s_driver_uninstall(I2S_NUM_0);
        }
        if (f) fclose(f);
        xSemaphoreTake(s_mx, portMAX_DELAY);
        if (s_gen == gen) s_play = false;
        xSemaphoreGive(s_mx);
    }
}

void music_init(void)
{
    s_go = xSemaphoreCreateBinary();
    s_mx = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(music_task, "music", 4096, NULL, 7, NULL, 0);
}

void music_play(const char *wav, int tune, int volume)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    strlcpy(s_req.wav, wav ? wav : "", sizeof s_req.wav);
    s_req.tune = tune;
    s_req.vol = volume < 0 ? 0 : volume > 10 ? 10 : volume;
    s_gen++;
    s_play = true;
    xSemaphoreGive(s_mx);
    xSemaphoreGive(s_go);
}

void music_stop(void) { s_play = false; }
bool music_playing(void) { return s_play; }
