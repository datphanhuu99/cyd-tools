#include "can_mon.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
#define LOCK() portENTER_CRITICAL(&s_mux)
#define UNLOCK() portEXIT_CRITICAL(&s_mux)
#else
#include <pthread.h>
static pthread_mutex_t s_mux = PTHREAD_MUTEX_INITIALIZER;
#define LOCK() pthread_mutex_lock(&s_mux)
#define UNLOCK() pthread_mutex_unlock(&s_mux)
#endif

typedef struct {
    can_rec_t last;
    uint32_t count, shown; /* shown: count ở lần vẽ trước, để tính frame/s */
} entry_t;

static entry_t s_tab[CAN_MON_IDS];
static uint64_t s_key[CAN_MON_IDS]; /* extd:ID của s_tab[i]; ghi một lần, trước khi tăng s_ntab */
static size_t s_ntab;
static uint32_t s_gen;   /* tăng mỗi lần reset */
static uint32_t s_other; /* frame của ID không còn chỗ trong bảng */
static can_rec_t s_recent[CAN_MON_RECENT];
static uint32_t s_total;

/* ring 1 ghi / 1 đọc cho task ghi SD */
static can_rec_t *s_ring;
static uint32_t s_ring_len;
static atomic_uint s_head, s_tail, s_ring_lost;

bool can_mon_init(size_t ring_len)
{
    if (s_ring) return true;
    s_ring = malloc(ring_len * sizeof *s_ring);
    s_ring_len = s_ring ? ring_len : 0;
    return s_ring != NULL;
}

void can_mon_reset(void)
{
    LOCK();
    s_ntab = 0;
    s_gen++;
    s_other = 0;
    s_total = 0;
    UNLOCK();
    atomic_store(&s_ring_lost, 0);
}

void can_mon_push(const can_rec_t *r)
{
    /* chỉ task nhận sửa s_key/s_ntab nên tìm ngoài khoá được */
    const uint64_t key = (uint64_t)r->extd << 32 | r->id;
    size_t i = 0;
    while (i < s_ntab && s_key[i] != key) i++;
    LOCK();
    if (i < s_ntab) {
        s_tab[i].last = *r;
        s_tab[i].count++;
    } else if (i < CAN_MON_IDS) {
        s_key[i] = key;
        s_tab[i] = (entry_t){.last = *r, .count = 1};
        s_ntab++;
    } else {
        s_other++;
    }
    s_recent[s_total % CAN_MON_RECENT] = *r;
    s_total++;
    UNLOCK();

    if (!s_ring) return;
    unsigned h = atomic_load_explicit(&s_head, memory_order_relaxed);
    if (h - atomic_load_explicit(&s_tail, memory_order_acquire) >= s_ring_len) {
        atomic_fetch_add(&s_ring_lost, 1);
        return;
    }
    s_ring[h & (s_ring_len - 1)] = *r;
    atomic_store_explicit(&s_head, h + 1, memory_order_release);
}

size_t can_mon_pop(can_rec_t *out, size_t max)
{
    unsigned t = atomic_load_explicit(&s_tail, memory_order_relaxed);
    size_t n = atomic_load_explicit(&s_head, memory_order_acquire) - t;
    if (n > max) n = max;
    for (size_t i = 0; i < n; i++) out[i] = s_ring[(t + i) & (s_ring_len - 1)];
    atomic_store_explicit(&s_tail, t + n, memory_order_release);
    return n;
}

uint32_t can_mon_total(void)
{
    LOCK();
    uint32_t t = s_total;
    UNLOCK();
    return t;
}

uint32_t can_mon_ring_lost(void) { return atomic_load(&s_ring_lost); }

size_t can_mon_recent(can_rec_t *out, uint32_t *seen, uint32_t *skipped)
{
    LOCK();
    if (*seen > s_total) *seen = 0; /* vừa reset */
    uint32_t n = s_total - *seen;
    *skipped = n > CAN_MON_RECENT ? n - CAN_MON_RECENT : 0;
    n -= *skipped;
    for (uint32_t i = 0; i < n; i++) out[i] = s_recent[(s_total - n + i) % CAN_MON_RECENT];
    *seen = s_total;
    UNLOCK();
    return n;
}

/* ---------- định dạng (không dùng printf cho phần chạy theo từng frame) ---------- */
static char *hex(char *o, uint32_t v, int digits)
{
    static const char H[] = "0123456789ABCDEF";
    for (int i = digits - 1; i >= 0; i--) *o++ = H[(v >> (i * 4)) & 0xF];
    return o;
}

static int data_len(const can_rec_t *r) { return r->rtr ? 0 : r->dlc > 8 ? 8 : r->dlc; }

size_t can_fmt_row(char *o, const can_rec_t *r)
{
    char *p = hex(o, r->id, r->extd ? 8 : 3);
    while (p < o + 8) *p++ = ' ';
    if (r->rtr) {
        memcpy(p, " RTR", 4);
        p += 4;
    }
    for (int i = 0; i < data_len(r); i++) {
        *p++ = ' ';
        p = hex(p, r->data[i], 2);
    }
    *p = 0;
    return p - o;
}

size_t can_fmt_dump(char *o, const can_rec_t *r)
{
    char *p = o;
    *p++ = '(';
    char d[12];
    int n = 0;
    uint32_t s = r->us / 1000000, us = r->us % 1000000;
    do d[n++] = '0' + s % 10;
    while (s /= 10);
    while (n) *p++ = d[--n];
    *p++ = '.';
    for (int i = 5; i >= 0; i--, us /= 10) p[i] = '0' + us % 10;
    p += 6;
    memcpy(p, ") can0 ", 7);
    p = hex(p + 7, r->id, r->extd ? 8 : 3);
    *p++ = '#';
    if (r->rtr) *p++ = 'R';
    for (int i = 0; i < data_len(r); i++) p = hex(p, r->data[i], 2);
    *p++ = '\n';
    *p = 0;
    return p - o;
}

size_t can_fmt_slcan(char *o, const can_rec_t *r)
{
    char *p = o;
    *p++ = r->extd ? (r->rtr ? 'R' : 'T') : (r->rtr ? 'r' : 't');
    p = hex(p, r->id, r->extd ? 8 : 3);
    *p++ = '0' + (r->dlc > 8 ? 8 : r->dlc);
    for (int i = 0; i < data_len(r); i++) p = hex(p, r->data[i], 2);
    *p++ = '\r';
    *p = 0;
    return p - o;
}

size_t can_mon_table(char *buf, size_t size, uint32_t dt_ms)
{
    static uint8_t ord[CAN_MON_IDS]; /* thứ tự ID tăng dần; ID chỉ thêm vào cuối s_tab */
    static size_t nord;
    static uint32_t gen;
    size_t n, o = 0;
    uint32_t other;
    LOCK();
    n = s_ntab;
    other = s_other;
    if (gen != s_gen) nord = 0;
    gen = s_gen;
    UNLOCK();
    if (nord == 0 || n > nord) { /* chèn lại từ đầu: chỉ khi có ID mới */
        for (size_t i = 0; i < n; i++) {
            size_t j = i;
            for (; j > 0 && s_key[ord[j - 1]] > s_key[i]; j--) ord[j] = ord[j - 1];
            ord[j] = i;
        }
        nord = n;
    }
    if (size) buf[0] = 0;
    for (size_t i = 0; i < n && o + CAN_MON_LINE < size; i++) {
        entry_t *e = &s_tab[ord[i]];
        LOCK();
        can_rec_t r = e->last;
        uint32_t d = e->count - e->shown;
        e->shown = e->count;
        UNLOCK();
        size_t l = can_fmt_row(buf + o, &r);
        o += l;
        o += snprintf(buf + o, size - o, "%*u\n", (int)(37 - l), (unsigned)(dt_ms ? (uint64_t)d * 1000 / dt_ms : 0));
    }
    if (other && o + CAN_MON_LINE < size) snprintf(buf + o, size - o, "+%u frame (ID khac)\n", (unsigned)other);
    return n;
}
