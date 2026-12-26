/* Gemini Live (WebSocket/TLS) với đầu vào chữ.
 * Mỗi câu hỏi = một phiên: nối -> setup (AUDIO + outputAudioTranscription) -> clientContent -> chờ turnComplete.
 * JSON trả về được phân tích kiểu luồng (không gom cả message): "data" (base64 PCM 24 kHz) ->
 * hạ 12 kHz 8-bit -> audio_rec_*; "text" (phiên âm) -> bộ đệm câu trả lời cho LCD/web.
 * Chữ hiện trước; sau turnComplete mới phát tiếng (audio.c). */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "app.h"
#include "cyd_audio.h"
#include "cyd_settings.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "cyd_sys.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define TAG "gemini"
#define HOST "generativelanguage.googleapis.com"
#define ANS_MAX 3000

extern const char google_roots_pem_start[] asm("_binary_google_roots_pem_start");

static esp_websocket_client_handle_t s_ws;
static volatile bool s_ready, s_done, s_err, s_busy;
static char s_status[48] = "Idle";
static char s_ans[ANS_MAX + 1];
static volatile size_t s_ans_len;
static SemaphoreHandle_t s_ans_mx;   /* bảo vệ s_ans / s_ans_len / s_seq: MỘT bộ đệm dùng chung */
static volatile uint32_t s_seq;
static char s_q[300];
static SemaphoreHandle_t s_go;

const char *gemini_status(void) { return s_status; }
bool gemini_busy(void) { return s_busy; }
static void set_status(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_status(const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    vsnprintf(s_status, sizeof(s_status), fmt, a);
    va_end(a);
    ESP_LOGI(TAG, "status: %s", s_status);
}

/* Khoá bộ đệm câu trả lời: trả con trỏ (NUL-terminated) + số thứ tự. Giữ khoá ngắn (chép/đặt label). */
const char *gemini_answer_lock(uint32_t *seq)
{
    xSemaphoreTake(s_ans_mx, portMAX_DELAY);
    if (seq) *seq = s_seq;
    return s_ans;
}
void gemini_answer_unlock(void) { xSemaphoreGive(s_ans_mx); }

/* Chép tối đa n-1 byte từ vị trí off (web gửi từng đoạn nhỏ, không giữ khoá lúc gửi mạng). */
size_t gemini_answer_part(size_t off, char *out, size_t n)
{
    size_t l = 0;
    xSemaphoreTake(s_ans_mx, portMAX_DELAY);
    if (off < s_ans_len) { l = s_ans_len - off < n - 1 ? s_ans_len - off : n - 1; memcpy(out, s_ans + off, l); }
    xSemaphoreGive(s_ans_mx);
    out[l] = 0;
    return l;
}

bool gemini_ask(const char *q)
{
    if (s_busy || !q || !*q) return false;
    strncpy(s_q, q, sizeof(s_q) - 1);
    s_q[sizeof(s_q) - 1] = 0;
    s_busy = true;
    xSemaphoreGive(s_go);
    return true;
}

static void ans_put(char c)
{
    xSemaphoreTake(s_ans_mx, portMAX_DELAY);
    if (s_ans_len < ANS_MAX) { s_ans[s_ans_len++] = c; s_ans[s_ans_len] = 0; s_seq++; }
    xSemaphoreGive(s_ans_mx);
}

/* ---------- hạ mẫu 24 kHz -> 12 kHz (FIR 31 tap, cắt ~5 kHz) ---------- */
#define FIR_N 31
static int16_t s_fir[FIR_N];
static void fir_init(void)
{
    double h[FIR_N], sum = 0, fc = 5000.0 / 24000.0;
    for (int i = 0; i < FIR_N; i++) {
        int m = i - FIR_N / 2;
        double x = m ? sin(2 * M_PI * fc * m) / (M_PI * m) : 2 * fc;
        h[i] = x * (0.54 - 0.46 * cos(2 * M_PI * i / (FIR_N - 1)));
        sum += h[i];
    }
    for (int i = 0; i < FIR_N; i++) s_fir[i] = (int16_t)lround(h[i] / sum * 0.9 * 32767);
}

static struct {
    char win[40];
    int st;              /* 0 tìm từ khoá, 1 chờ ", 2 base64, 3 chuỗi text */
    uint8_t q[4]; int qn;
    uint8_t lo; bool has_lo;
    int16_t hist[32]; int hpos, accn;
    int esc;             /* 0 không, 1 sau '\', >=2 đang đọc \uXXXX */
    uint8_t ob[128]; int on;
} P;
static volatile size_t s_rx;

static void ob_flush(void)
{
    if (P.on) { cyd_audio_rec_put(P.ob, P.on); P.on = 0; }
}

static int b64v(uint8_t c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

static void pcm_byte(uint8_t b)
{
    if (!P.has_lo) { P.lo = b; P.has_lo = true; return; }
    P.has_lo = false;
    P.hist[P.hpos] = (int16_t)(P.lo | (b << 8));
    P.hpos = (P.hpos + 1) & 31;
    if (++P.accn == 2) {
        P.accn = 0;
        int32_t a = 0;
        for (int i = 0; i < FIR_N; i++) a += s_fir[i] * P.hist[(P.hpos - 1 - i) & 31];
        a >>= 15;
        if (a > 32767) a = 32767;
        if (a < -32768) a = -32768;
        P.ob[P.on++] = (uint8_t)((a >> 8) + 128);
        if (P.on == sizeof(P.ob)) ob_flush();
    }
}

static void text_char(uint8_t c)
{
    if (P.esc >= 2) {                      /* \uXXXX: bỏ, riêng ’ ‘ thành ' */
        if (++P.esc == 6) {
            P.esc = 0;
            ans_put('\'');
        }
        return;
    }
    if (P.esc == 1) {
        P.esc = 0;
        if (c == 'n') ans_put('\n');
        else if (c == 'u') P.esc = 2;
        else if (c == '"' || c == '\\' || c == '/') ans_put(c);
        return;
    }
    if (c == '\\') { P.esc = 1; return; }
    if (c >= 0x80) return;                 /* UTF-8: bỏ (font không có glyph tiếng Việt) */
    if (c >= 32 || c == '\n') ans_put(c);
}

static bool win_ends(const char *kw)
{
    size_t k = strlen(kw), w = strlen(P.win);
    return w >= k && !memcmp(P.win + w - k, kw, k);
}

static void parse(const char *d, int len)
{
    s_rx += len;
    for (int i = 0; i < len; i++) {
        uint8_t c = d[i];
        if (P.st == 2) {
            if (c == '"') { P.st = 0; continue; }
            int v = b64v(c);
            if (v < 0) continue;
            P.q[P.qn++] = v;
            if (P.qn == 4) {
                pcm_byte((P.q[0] << 2) | (P.q[1] >> 4));
                pcm_byte((P.q[1] << 4) | (P.q[2] >> 2));
                pcm_byte((P.q[2] << 6) | P.q[3]);
                P.qn = 0;
            }
            continue;
        }
        if (P.st == 3) {
            if (c == '"' && P.esc == 0) { P.st = 0; P.win[0] = 0; continue; }
            text_char(c);
            continue;
        }
        if (P.st == 1) {
            if (c == '"') { P.st = P.qn == 3 ? 3 : 2; P.qn = 0; P.esc = 0; }
            else if (c != ' ' && c != '\n') P.st = 0;
            continue;
        }
        size_t w = strlen(P.win);
        if (w == sizeof(P.win) - 1) { memmove(P.win, P.win + 1, w); w--; }
        if (c == ' ' || c == '\n' || c == '\r') continue;
        P.win[w] = c; P.win[w + 1] = 0;
        if (win_ends("\"data\":")) { P.st = 1; P.qn = 0; }
        else if (win_ends("\"outputTranscription\":{\"text\":")) { P.st = 1; P.qn = 3; }
        else if (win_ends("\"setupComplete\"")) s_ready = true;
        else if (win_ends("\"turnComplete\"")) { ob_flush(); s_done = true; }
        else if (win_ends("\"error\"")) ESP_LOGW(TAG, "server error: %.*s", len - i > 200 ? 200 : len - i, d + i);
    }
    ob_flush();
}

/* ---------- tìm model hỗ trợ Live ---------- */
#define NCAND 8
static char s_cand[NCAND][88];
static int s_ncand;

/* Đọc danh sách model theo luồng: chỉ tính bidiGenerateContent nằm trong supportedGenerationMethods của
 * chính model hiện tại ("name" xuất hiện trước). Xếp hạng: native-audio > live > còn lại. */
static bool discover_models(const char *key)
{
    char url[200];
    snprintf(url, sizeof(url), "https://" HOST "/v1beta/models?pageSize=1000&key=%s", key);
    esp_http_client_config_t c = { .url = url, .cert_pem = google_roots_pem_start, .timeout_ms = 15000, .buffer_size = 1024 };
    esp_http_client_handle_t h = esp_http_client_init(&c);
    s_ncand = 0;
    if (esp_http_client_open(h, 0) != ESP_OK) { esp_http_client_cleanup(h); return false; }
    esp_http_client_fetch_headers(h);
    int code = esp_http_client_get_status_code(h);
    static struct { char n[88]; int sc; } cs[NCAND];
    int ncs = 0;
    char buf[512], cur[88] = "", win[40] = "";
    int cap = -1, r;
    bool inmeth = false;
    while ((r = esp_http_client_read(h, buf, sizeof(buf))) > 0) {
        for (int i = 0; i < r; i++) {
            char ch = buf[i];
            if (cap >= 0) {
                if (ch == '"' || cap == (int)sizeof(cur) - 1) { cur[cap] = 0; cap = -1; inmeth = false; }
                else cur[cap++] = ch;
                continue;
            }
            if (ch == ' ' || ch == '\n' || ch == '\r') continue;
            size_t w = strlen(win);
            if (w == sizeof(win) - 1) { memmove(win, win + 1, w); w--; }
            win[w] = ch; win[w + 1] = 0;
            w++;
            if (w >= 15 && !memcmp(win + w - 15, "\"name\":\"models/", 15)) cap = 0;
            else if (w >= 29 && !memcmp(win + w - 29, "supportedGenerationMethods\":[", 29 - 3)) inmeth = true;
            else if (ch == ']') inmeth = false;
            else if (inmeth && *cur && w >= 20 && !memcmp(win + w - 20, "bidiGenerateContent\"", 20)) {
                int sc = strstr(cur, "native-audio") ? 3 : strstr(cur, "live") ? 2 : 1;
                if (ncs < NCAND) { strncpy(cs[ncs].n, cur, 87); cs[ncs++].sc = sc; }
                else {                         /* thay phần tử điểm thấp nhất nếu tốt hơn */
                    int lo = 0;
                    for (int j = 1; j < NCAND; j++) if (cs[j].sc < cs[lo].sc) lo = j;
                    if (sc > cs[lo].sc) { strncpy(cs[lo].n, cur, 87); cs[lo].sc = sc; }
                }
            }
        }
    }
    esp_http_client_cleanup(h);
    if (code != 200) { ESP_LOGE(TAG, "list models HTTP %d (bad key?)", code); return false; }
    for (int sc = 3; sc >= 1; sc--)
        for (int j = 0; j < ncs; j++)
            if (cs[j].sc == sc && s_ncand < NCAND) snprintf(s_cand[s_ncand++], 88, "models/%s", cs[j].n);
    for (int j = 0; j < s_ncand; j++) ESP_LOGI(TAG, "candidate %d: %s", j, s_cand[j]);
    return s_ncand > 0;
}

/* ---------- phiên WebSocket ---------- */
static void ws_ev(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_websocket_event_data_t *e = data;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:
        xTaskNotifyGive((TaskHandle_t)arg);
        break;
    case WEBSOCKET_EVENT_DATA:
        if (e->op_code == 0x8) {
            ESP_LOGW(TAG, "server closed: %.*s", e->data_len > 2 ? e->data_len - 2 : 0, e->data_ptr + 2);
            s_err = true;
            break;
        }
        if (e->payload_offset == 0) { P.st = 0; P.qn = 0; P.win[0] = 0; P.esc = 0; }
        if (e->data_len > 0 && e->op_code != 0x9 && e->op_code != 0xA) parse(e->data_ptr, e->data_len);
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_ERROR:
        s_err = true;
        break;
    }
}

static void session_stop(void)
{
    if (s_ws) {
        esp_websocket_client_stop(s_ws);
        esp_websocket_client_destroy(s_ws);
        s_ws = NULL;
    }
}

static int json_esc(char *o, size_t n, const char *s)
{
    size_t k = 0;
    for (; *s && k + 3 < n; s++) {
        if (*s == '"' || *s == '\\') { o[k++] = '\\'; o[k++] = *s; }
        else if (*s == '\n' || *s == '\r' || *s == '\t') o[k++] = ' ';
        else o[k++] = *s;
    }
    o[k] = 0;
    return k;
}

static const char *PROMPT =
    "You are a helpful assistant answering through a small speaker and a tiny screen. "
    "Answer in English in at most 3 short sentences. Use plain ASCII text, no markdown, no lists, no emoji.";

static void heap_log(const char *when)
{
    ESP_LOGI(TAG, "[heap %s] free=%u min=%u", when, (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size());
}

static bool wait_flag(volatile bool *f, int ms)
{
    int64_t t0 = esp_timer_get_time();
    while (!*f && !s_err && esp_timer_get_time() - t0 < (int64_t)ms * 1000) { esp_task_wdt_reset(); vTaskDelay(pdMS_TO_TICKS(50)); }
    return *f;
}

/* 0 = xong, 1 = setup bị từ chối (thử model khác), 2 = lỗi khác */
static int session(const char *key, const char *model, bool save)
{
    static char uri[200], js[700], qe[640];
    s_ready = s_done = s_err = false;
    memset(&P, 0, sizeof(P));
    s_rx = 0;
    cyd_audio_rec_begin("/sd/gemini.pcm");
    snprintf(uri, sizeof(uri), "wss://" HOST "/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent?key=%s", key);
    esp_websocket_client_config_t c = {
        .uri = uri,
        .cert_pem = google_roots_pem_start,
        .buffer_size = 4096,                 /* message lớn (audio base64) ít bị cắt khúc */
        .task_stack = 6144,
        .task_prio = 5,
        .disable_auto_reconnect = true,
    };
    if (!cyd_heap_ok(24 * 1024, 16 * 1024)) {   /* TLS cần ~2x16 KB bộ đệm + dự phòng */
        set_status("Low memory");
        cyd_audio_rec_end();
        return 2;
    }
    set_status("Connecting");
    heap_log("before ws");
    s_ws = esp_websocket_client_init(&c);
    esp_websocket_register_events(s_ws, WEBSOCKET_EVENT_ANY, ws_ev, xTaskGetCurrentTaskHandle());
    ulTaskNotifyTake(pdTRUE, 0);
    esp_websocket_client_start(s_ws);
    bool up = false;
    for (int i = 0; i < 15 && !up; i++) { esp_task_wdt_reset(); up = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000)); }
    if (!up) {
        set_status("Error: connect"); session_stop(); cyd_audio_rec_end(); return 2;
    }
    heap_log("ws up");
    int n = snprintf(js, sizeof(js),
        "{\"setup\":{\"model\":\"%s\",\"generationConfig\":{\"responseModalities\":[\"AUDIO\"]},"
        "\"outputAudioTranscription\":{},\"systemInstruction\":{\"parts\":[{\"text\":\"%s\"}]}}}", model, PROMPT);
    esp_websocket_client_send_text(s_ws, js, n, pdMS_TO_TICKS(3000));
    if (!wait_flag(&s_ready, 15000)) {
        ESP_LOGW(TAG, "setup failed for %s", model); session_stop(); cyd_audio_rec_end(); return 1;
    }
    if (save) cyd_set_put(NS, "model", model);
    json_esc(qe, sizeof(qe), s_q);
    n = snprintf(js, sizeof(js),
        "{\"clientContent\":{\"turns\":[{\"role\":\"user\",\"parts\":[{\"text\":\"%s\"}]}],\"turnComplete\":true}}", qe);
    esp_websocket_client_send_text(s_ws, js, n, pdMS_TO_TICKS(3000));
    set_status("Thinking");
    bool ok = wait_flag(&s_done, 60000);
    vTaskDelay(pdMS_TO_TICKS(300));      /* phiên âm có thể đến ngay sau turnComplete */
    heap_log("answer done");
    session_stop();
    size_t bytes = cyd_audio_rec_end();
    ESP_LOGI(TAG, "rx %u B, text %u chars, audio %u samples", (unsigned)s_rx, (unsigned)s_ans_len, (unsigned)bytes);
    if (!ok && !s_ans_len) { set_status("Error: no answer"); return 2; }
    if (bytes) {
        set_status("Speaking");
        heap_log("play");
        esp_task_wdt_delete(NULL);          /* phát tiếng chặn lâu (tới hàng chục giây) */
        cyd_audio_play(AUDIO_RATE);
        esp_task_wdt_add(NULL);
    }
    set_status("Done");
    return 0;
}

static void run_question(void)
{
    static char key[64], model[96];
    xSemaphoreTake(s_ans_mx, portMAX_DELAY);
    s_ans_len = 0; s_ans[0] = 0; s_seq++;
    xSemaphoreGive(s_ans_mx);
    cyd_set_get(NS, "key", key, sizeof(key));
    if (!*key) { set_status("No API key"); return; }
    if (!cyd_net_ready()) { set_status("No Wi-Fi"); return; }
    cyd_set_get(NS, "model", model, sizeof(model));
    int r = 1;
    if (*model) {
        r = session(key, model, false);
        if (r == 0) { set_status("Done"); return; }
    }
    if (r != 1) return;
    set_status("Finding model");
    if (!discover_models(key)) { set_status("Error: model list (key?)"); return; }
    for (int i = 0; i < s_ncand; i++) {
        if (!strcmp(s_cand[i], model)) continue;
        ESP_LOGI(TAG, "trying %s", s_cand[i]);
        r = session(key, s_cand[i], true);
        if (r != 1) return;
    }
    set_status("Error: no usable model");
}

static void gemini_task(void *arg)
{
    esp_task_wdt_add(NULL);
    for (;;) {
        esp_task_wdt_reset();
        if (xSemaphoreTake(s_go, pdMS_TO_TICKS(1000)) != pdTRUE) continue;
        run_question();
        s_busy = false;
    }
}

void gemini_start(void)
{
    fir_init();
    s_ans_mx = xSemaphoreCreateMutex();
    s_go = xSemaphoreCreateBinary();
    xTaskCreatePinnedToCore(gemini_task, "gemini", 4096, NULL, 4, NULL, 1);
}
