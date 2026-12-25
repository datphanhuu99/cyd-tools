#include "tune.h"
#include <math.h>
#include <string.h>

typedef struct { uint8_t midi, dur; } note_t; /* midi 0 = nghỉ */

/* Các giai điệu thuộc phạm vi công cộng */
static const note_t ODE[] = {{76, 2}, {76, 2}, {77, 2}, {79, 2}, {79, 2}, {77, 2}, {76, 2}, {74, 2}, {72, 2}, {72, 2},
                             {74, 2}, {76, 2}, {76, 3}, {74, 1}, {74, 4}, {76, 2}, {76, 2}, {77, 2}, {79, 2}, {79, 2},
                             {77, 2}, {76, 2}, {74, 2}, {72, 2}, {72, 2}, {74, 2}, {76, 2}, {74, 3}, {72, 1}, {72, 4}, {0, 4}};
static const note_t TWINKLE[] = {{72, 2}, {72, 2}, {79, 2}, {79, 2}, {81, 2}, {81, 2}, {79, 4}, {77, 2}, {77, 2},
                                 {76, 2}, {76, 2}, {74, 2}, {74, 2}, {72, 4}, {79, 2}, {79, 2}, {77, 2}, {77, 2},
                                 {76, 2}, {76, 2}, {74, 4}, {79, 2}, {79, 2}, {77, 2}, {77, 2}, {76, 2}, {76, 2},
                                 {74, 4}, {72, 2}, {72, 2}, {79, 2}, {79, 2}, {81, 2}, {81, 2}, {79, 4}, {77, 2},
                                 {77, 2}, {76, 2}, {76, 2}, {74, 2}, {74, 2}, {72, 4}, {0, 4}};
static const note_t ELISE[] = {{88, 1}, {87, 1}, {88, 1}, {87, 1}, {88, 1}, {83, 1}, {86, 1}, {84, 1}, {81, 3}, {72, 1},
                               {76, 1}, {81, 1}, {83, 3}, {76, 1}, {80, 1}, {83, 1}, {84, 3}, {76, 1}, {88, 1}, {87, 1},
                               {88, 1}, {87, 1}, {88, 1}, {83, 1}, {86, 1}, {84, 1}, {81, 3}, {72, 1}, {76, 1}, {81, 1},
                               {83, 3}, {76, 1}, {84, 1}, {83, 1}, {81, 4}, {0, 4}};
static const struct { const note_t *n; size_t len; uint16_t unit_ms; } T[TUNE_COUNT] = {
    {ODE, sizeof ODE / sizeof *ODE, 210}, {TWINKLE, sizeof TWINKLE / sizeof *TWINKLE, 230}, {ELISE, sizeof ELISE / sizeof *ELISE, 190}};
const char *const TUNE_NAMES[TUNE_COUNT] = {"Ode to Joy", "Twinkle", "Fur Elise"};

static void load(tune_t *t)
{
    note_t n = T[t->tune].n[t->idx];
    t->pos = 0;
    t->len = (uint32_t)n.dur * T[t->tune].unit_ms * TUNE_RATE / 1000;
    t->on = n.midi ? t->len * 9 / 10 : 0; /* hở 10% để các nốt trùng tách nhau */
    float hz = 440.0f * powf(2.0f, (n.midi - 69) / 12.0f);
    t->step = (uint32_t)(hz / TUNE_RATE * 4294967296.0f);
    t->phase = 0;
}

void tune_start(tune_t *t, int tune)
{
    t->tune = tune >= 0 && tune < TUNE_COUNT ? tune : 0;
    t->idx = 0;
    load(t);
}

static int32_t tri(uint32_t ph) /* -32767..32767, qua 0 ở pha 0 */
{
    int32_t v = (int32_t)((ph + 0x40000000u) >> 15); /* 0..131071 */
    return (v < 65536 ? v : 131071 - v) - 32768;
}

void tune_gen(tune_t *t, int16_t *out, size_t n)
{
    enum { ATTACK = TUNE_RATE / 200 };
    for (size_t i = 0; i < n; i++) {
        int32_t s = 0;
        if (t->pos < t->on) {
            /* tam giác + bồi âm bậc 2 cho gần tiếng hộp nhạc; âm lượng giảm dần về 0 */
            s = (tri(t->phase) * 3 + tri(t->phase * 2)) / 4;
            uint32_t env = (t->on - t->pos) * 256 / t->on;
            if (t->pos < ATTACK) env = env * t->pos / ATTACK;
            s = s * (int32_t)env / 256;
        }
        out[i] = s;
        t->phase += t->step;
        if (++t->pos >= t->len) {
            t->idx = (t->idx + 1) % T[t->tune].len;
            load(t);
        }
    }
}

static uint32_t le32(const uint8_t *b) { return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24; }
static uint16_t le16(const uint8_t *b) { return b[0] | b[1] << 8; }

bool wav_open(FILE *f, wav_t *w)
{
    uint8_t b[16];
    bool fmt = false;
    memset(w, 0, sizeof *w);
    if (fseek(f, 0, SEEK_END) != 0) return false;
    long fsz = ftell(f);
    rewind(f);
    if (fsz < 12 || fread(b, 1, 12, f) != 12 || memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) return false;
    for (uint32_t off = 12; off + 8 <= (uint32_t)fsz;) {
        if (fseek(f, off, SEEK_SET) != 0 || fread(b, 1, 8, f) != 8) return false;
        uint32_t len = le32(b + 4), room = (uint32_t)fsz - off - 8;
        if (!memcmp(b, "fmt ", 4)) {
            if (len < 16 || fread(b, 1, 16, f) != 16) return false;
            w->ch = le16(b + 2);
            w->rate = le32(b + 4);
            w->bytes = le16(b + 14) / 8;
            fmt = le16(b) == 1 && (w->ch == 1 || w->ch == 2) && (le16(b + 14) == 8 || le16(b + 14) == 16) &&
                  w->rate >= 8000 && w->rate <= 48000;
            if (!fmt) return false;
        } else if (!memcmp(b, "data", 4)) {
            if (!fmt) return false;
            if (len > room) len = room; /* file cụt / ghi stream */
            w->data_off = off + 8;
            w->data_len = len - len % (w->ch * w->bytes);
            return w->data_len > 0 && wav_rewind(f, w);
        }
        if (len >= room) return false;
        off += 8 + len + (len & 1);
    }
    return false;
}

bool wav_rewind(FILE *f, wav_t *w)
{
    w->pos = 0;
    return fseek(f, w->data_off, SEEK_SET) == 0;
}

size_t wav_read(FILE *f, wav_t *w, int16_t *out, size_t n)
{
    uint8_t b[512];
    size_t fr = w->ch * w->bytes, got = 0;
    while (got < n) {
        size_t want = (n - got) * fr;
        if (want > sizeof b) want = sizeof b;
        if (want > w->data_len - w->pos) want = w->data_len - w->pos;
        size_t r = want ? fread(b, 1, want, f) / fr : 0;
        if (!r) break;
        w->pos += r * fr;
        for (size_t i = 0; i < r; i++) {
            int32_t s = 0;
            for (int c = 0; c < w->ch; c++) {
                const uint8_t *q = b + i * fr + c * w->bytes;
                s += w->bytes == 2 ? (int16_t)le16(q) : ((int)q[0] - 128) * 256;
            }
            out[got++] = s / w->ch;
        }
    }
    return got;
}
