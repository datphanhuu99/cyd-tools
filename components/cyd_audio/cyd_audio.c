/* Phát luồng PCM 8-bit ra DAC2 (GPIO26) qua I2S built-in DAC, vòng đệm RAM + task phát. */
#include <stdlib.h>
#include <string.h>
#include "cyd_audio.h"
#include "cyd_bsp.h"
#include "driver/i2s.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define TAG "cyd_audio"
#define RING_BIG (24 * 1024)
#define RING_SMALL (12 * 1024)

static RingbufHandle_t s_rb;
static SemaphoreHandle_t s_done;
static TaskHandle_t s_task;
static volatile bool s_ended, s_playing, s_running;
static int s_rate = 12000;
static size_t s_samples;
static uint32_t s_under;
static bool s_failed;

static void player(void *arg)
{
    i2s_config_t c = {
        .mode = I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_DAC_BUILT_IN,
        .sample_rate = s_rate,
        .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
        .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,
        .communication_format = I2S_COMM_FORMAT_STAND_MSB,
        .intr_alloc_flags = 0,
        .dma_buf_count = 4,
        .dma_buf_len = 256,
        .use_apll = false,
        .tx_desc_auto_clear = true,
    };
    static uint16_t out[1024];   /* stereo 16-bit: mẫu 8-bit ở byte cao */
    size_t bw;
    size_t prebuf = s_rate * 400 / 1000;
    bool ok = i2s_driver_install(I2S_NUM_0, &c, 0, NULL) == ESP_OK;
    if (ok) {
        /* Chỉ DAC2 (GPIO26). KHÔNG i2s_set_pin(NULL): nó bật cả DAC1 = GPIO25 = CLK cảm ứng. */
        i2s_set_dac_mode(I2S_DAC_CHANNEL_LEFT_EN);
        for (;;) {                                   /* đệm ~400 ms (hoặc hết dữ liệu) rồi mới phát */
            size_t waiting = 0;
            vRingbufferGetInfo(s_rb, NULL, NULL, NULL, NULL, &waiting);
            if (waiting >= prebuf || s_ended) break;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        for (int i = 0; i < 256 * 2; i++) out[i] = 0x8000;
        i2s_write(I2S_NUM_0, out, 256 * 4, &bw, portMAX_DELAY);   /* im lặng mức giữa trước khi phát */
        s_playing = true;
        for (;;) {
            size_t n = 0;
            uint8_t *d = xRingbufferReceiveUpTo(s_rb, &n, pdMS_TO_TICKS(20), 512);
            if (!d) {
                if (s_ended) break;
                s_under++;
                /* hụt dữ liệu: im lặng cho tới khi đệm lại ~400 ms (vài quãng nghỉ dài thay vì giật liên tục) */
                for (;;) {
                    size_t waiting = 0;
                    vRingbufferGetInfo(s_rb, NULL, NULL, NULL, NULL, &waiting);
                    if (waiting >= prebuf || s_ended) break;
                    for (int i = 0; i < 128 * 2; i++) out[i] = 0x8000;
                    i2s_write(I2S_NUM_0, out, 128 * 4, &bw, portMAX_DELAY);
                }
                continue;
            }
            for (size_t i = 0; i < n; i++) out[2 * i] = out[2 * i + 1] = (uint16_t)d[i] << 8;
            vRingbufferReturnItem(s_rb, d);
            i2s_write(I2S_NUM_0, out, n * 4, &bw, portMAX_DELAY);
        }
        for (int i = 0; i < 256 * 2; i++) out[i] = 0x8000;
        i2s_write(I2S_NUM_0, out, 256 * 4, &bw, portMAX_DELAY);
        i2s_zero_dma_buffer(I2S_NUM_0);
        vTaskDelay(pdMS_TO_TICKS(60));
        i2s_driver_uninstall(I2S_NUM_0);
        cyd_tp_pin_restore();                        /* trả GPIO25 cho touch bit-bang */
    } else {
        ESP_LOGE(TAG, "i2s install failed");
    }
    ESP_LOGI(TAG, "played %u samples, underruns %u", (unsigned)s_samples, (unsigned)s_under);
    vRingbufferDelete(s_rb);
    s_rb = NULL;
    s_playing = false;
    s_running = false;
    xSemaphoreGive(s_done);
    s_task = NULL;
    vTaskDelete(NULL);
}

void cyd_audio_stream_begin(int rate)
{
    if (!s_done) s_done = xSemaphoreCreateBinary();
    xSemaphoreTake(s_done, 0);
    s_rate = rate > 0 ? rate : 12000;
    s_ended = s_playing = s_failed = false;
    s_samples = 0;
    s_under = 0;
}

static bool start(void)
{
    size_t big = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    size_t sz = big >= RING_BIG + 12288 ? RING_BIG : big >= RING_SMALL + 12288 ? RING_SMALL : 0;
    if (!sz) { s_failed = true; ESP_LOGW(TAG, "no RAM for audio (largest %u)", (unsigned)big); return false; }
    s_rb = xRingbufferCreate(sz, RINGBUF_TYPE_BYTEBUF);
    if (!s_rb) { s_failed = true; return false; }
    s_running = true;
    if (xTaskCreatePinnedToCore(player, "audio", 3072, NULL, 6, &s_task, 0) != pdPASS) {
        vRingbufferDelete(s_rb);
        s_rb = NULL;
        s_running = false;
        s_failed = true;
        return false;
    }
    return true;
}

void cyd_audio_stream_put(const uint8_t *p, size_t n)
{
    if (s_failed || s_ended) return;
    if (!s_running && !start()) return;
    s_samples += n;
    xRingbufferSend(s_rb, p, n, pdMS_TO_TICKS(5000));
}

void cyd_audio_stream_end(void) { s_ended = true; }
bool cyd_audio_playing(void) { return s_playing; }
size_t cyd_audio_samples(void) { return s_samples; }
uint32_t cyd_audio_underruns(void) { return s_under; }

bool cyd_audio_wait_done(int timeout_ms)
{
    if (!s_running) return true;
    if (xSemaphoreTake(s_done, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) return true;
    return !s_running;
}
