/* Ghi âm thanh Gemini (PCM 8-bit unsigned, 12 kHz) vào /sd/gemini.pcm (hoặc RAM nếu không có SD),
 * rồi phát ra loa CYD: I2S built-in DAC, kênh trái = DAC2 = GPIO26 (ampli loa). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cyd_audio.h"
#include "cyd_bsp.h"
#include "cyd_sys.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "driver/i2s.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG "cyd_audio"
#define DEF_PATH CYD_SD_MOUNT "/audio.pcm"
static char s_path[64] = DEF_PATH;

static FILE *s_f;
static uint8_t *s_ram;
static size_t s_ram_cap;
static size_t s_len;
static uint8_t s_chunk[256];
static size_t s_cn;

static void flush_chunk(void)
{
    if (!s_cn) return;
    if (s_f) {
        if (fwrite(s_chunk, 1, s_cn, s_f) == s_cn) s_len += s_cn;
    } else if (s_ram && s_len + s_cn <= s_ram_cap) {
        memcpy(s_ram + s_len, s_chunk, s_cn);
        s_len += s_cn;
    }
    s_cn = 0;
}

void cyd_audio_rec_begin(const char *path)
{
    snprintf(s_path, sizeof(s_path), "%s", path ? path : DEF_PATH);
    s_len = s_cn = 0;
    if (s_f) { fclose(s_f); s_f = NULL; }
    if (cyd_sd_mounted()) s_f = fopen(s_path, "wb");
    ESP_LOGI(TAG, "record to %s", s_f ? "SD" : "RAM (48KB cap, allocated on first sample)");
}

void cyd_audio_rec_put(const uint8_t *p, size_t n)
{
    if (!s_f && !s_ram) {            /* co lại theo khối liên tục còn lại (dự phòng 8 KB), không thì không ghi */
        size_t big = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
        s_ram_cap = big >= CYD_AUDIO_RAM_MAX + 8192 ? CYD_AUDIO_RAM_MAX : big >= 24 * 1024 + 8192 ? 24 * 1024 : 0;
        if (s_ram_cap) s_ram = malloc(s_ram_cap);
    }   /* sau bắt tay TLS (đỉnh RAM) */
    for (size_t i = 0; i < n; i++) {
        s_chunk[s_cn++] = p[i];
        if (s_cn == sizeof(s_chunk)) flush_chunk();
    }
}

size_t cyd_audio_rec_end(void)
{
    flush_chunk();
    if (s_f) { fclose(s_f); s_f = NULL; }
    return s_len;
}

void cyd_audio_play(int rate)
{
    if (!s_len || rate <= 0) return;
    FILE *f = NULL;
    if (!s_ram) {
        f = fopen(s_path, "rb");
        if (!f) return;
    }
    i2s_config_t c = {
        .mode = I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_DAC_BUILT_IN,
        .sample_rate = rate,
        .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
        .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,
        .communication_format = I2S_COMM_FORMAT_STAND_MSB,
        .intr_alloc_flags = 0,
        .dma_buf_count = 4,
        .dma_buf_len = 256,
        .use_apll = false,
        .tx_desc_auto_clear = true,
    };
    if (i2s_driver_install(I2S_NUM_0, &c, 0, NULL) != ESP_OK) { ESP_LOGE(TAG, "i2s install failed"); if (f) fclose(f); return; }
    /* Chỉ DAC2 (GPIO26). KHÔNG gọi i2s_set_pin(NULL): nó bật cả DAC1 = GPIO25 = CLK cảm ứng XPT2046 -> chết touch. */
    i2s_set_dac_mode(I2S_DAC_CHANNEL_LEFT_EN);
    static uint8_t in[512];
    static uint16_t out[1024];   /* stereo 16-bit: 8-bit mẫu nằm ở byte cao */
    size_t pos = 0, bw;
    /* đệm im lặng 0x80 để loa/ampli ổn định trước khi phát */
    for (int i = 0; i < 1024; i++) out[i] = 0x8000;
    i2s_write(I2S_NUM_0, out, sizeof(out), &bw, portMAX_DELAY);
    for (;;) {
        size_t n;
        if (f) n = fread(in, 1, sizeof(in), f);
        else { n = s_len - pos > sizeof(in) ? sizeof(in) : s_len - pos; memcpy(in, s_ram + pos, n); pos += n; }
        if (!n) break;
        for (size_t i = 0; i < n; i++) out[2 * i] = out[2 * i + 1] = (uint16_t)in[i] << 8;
        i2s_write(I2S_NUM_0, out, n * 4, &bw, portMAX_DELAY);
    }
    for (int i = 0; i < 1024; i++) out[i] = 0x8000;
    i2s_write(I2S_NUM_0, out, sizeof(out), &bw, portMAX_DELAY);
    i2s_zero_dma_buffer(I2S_NUM_0);
    vTaskDelay(pdMS_TO_TICKS(100));
    i2s_driver_uninstall(I2S_NUM_0);
    cyd_tp_pin_restore();                        /* trả GPIO25 cho touch bit-bang */
    if (f) fclose(f);
    free(s_ram);
    s_ram = NULL;
    ESP_LOGI(TAG, "played %u samples (%u ms)", (unsigned)s_len, (unsigned)(s_len * 1000 / rate));
}
