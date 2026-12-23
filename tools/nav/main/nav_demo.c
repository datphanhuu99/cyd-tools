/* nav_demo: cảnh giả lập (giống scripts/nav-sim.py), đóng gói như điện thoại rồi bơm vào hàng đợi gói BLE.
 * Bật: menuconfig "CYD Nav" -> NAV_DEMO, hoặc /sd/config.json {"nav": {"nav_demo": 1}}. */
#include <math.h>
#include <string.h>
#include "cyd.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nav.h"

static bool s_on;
static uint8_t s_seq;
static uint8_t s_msg[NAV_MSG_MAX];

bool nav_demo_on(void) { return s_on; }

static void send_msg(const uint8_t *m, int n)
{
    const int CH = 242; /* MTU 247 - 3 (ATT) - 2 (seq, flags) */
    uint8_t p[NAV_PKT_MAX];
    for (int off = 0; off < n || off == 0; off += CH) {
        int k = n - off < CH ? n - off : CH;
        p[0] = s_seq++;
        p[1] = (off == 0 ? 1 : 0) | (off + k >= n ? 2 : 0);
        memcpy(p + 2, m + off, k);
        nav_ble_inject(p, k + 2);
        if (off + k >= n) break;
    }
}

static uint8_t *w16(uint8_t *p, int v) { p[0] = v; p[1] = v >> 8; return p + 2; }
static uint8_t *w32(uint8_t *p, int32_t v) { p = w16(p, v & 0xffff); return w16(p, (v >> 16) & 0xffff); }

/* Lộ trình chữ L (m): Nam -> Bắc theo x = 0, rẽ phải sang Đông theo y = 300 */
static const float RT[][2] = {{0, -800}, {0, 300}, {700, 300}};
#define NRT 3

static void send_map(uint16_t anchor)
{
    uint8_t *p = s_msg;
    *p++ = NAV_MAP_BEGIN;
    p = w16(p, anchor);
    p = w32(p, 107769000); /* 10.7769 N */
    p = w32(p, 1067009000); /* 106.7009 E */
    send_msg(s_msg, p - s_msg);
    int ways = 0;
    /* lưới phố mỗi 100 m trong ±1000 m, đường lớn mỗi 500 m */
    for (int dir = 0; dir < 2; dir++)
        for (int i = -10; i <= 10; i++) {
            p = s_msg;
            *p++ = NAV_WAY;
            p = w16(p, anchor);
            *p++ = (i % 5 == 0) ? (i == 0 ? 1 : 2) : (i % 2 ? 4 : 3);
            *p++ = 21;
            for (int j = -10; j <= 10; j++) {
                int a = i * 1000, b = j * 1000; /* dm */
                p = w16(p, dir ? b : a);
                p = w16(p, dir ? a : b);
            }
            send_msg(s_msg, p - s_msg);
            ways++;
        }
    /* vài lối đi chéo + đường service */
    for (int i = -4; i <= 4; i++) {
        p = s_msg;
        *p++ = NAV_WAY;
        p = w16(p, anchor);
        *p++ = i & 1 ? 6 : 5;
        *p++ = 2;
        p = w16(p, i * 2000 - 500);
        p = w16(p, -500);
        p = w16(p, i * 2000 + 500);
        p = w16(p, 500);
        send_msg(s_msg, p - s_msg);
        ways++;
    }
    p = s_msg;
    *p++ = NAV_MAP_END;
    p = w16(p, anchor);
    p = w16(p, ways);
    send_msg(s_msg, p - s_msg);

    p = s_msg;
    *p++ = NAV_ROUTE;
    p = w16(p, anchor);
    *p++ = 0;
    *p++ = 1;
    *p++ = NRT;
    for (int i = 0; i < NRT; i++) {
        p = w16(p, (int)(RT[i][0] * 10));
        p = w16(p, (int)(RT[i][1] * 10));
    }
    send_msg(s_msg, p - s_msg);
}

static void demo_task(void *arg)
{
    const float V = 12.0f; /* m/s ~ 43 km/h */
    float seglen[NRT - 1], total = 0;
    for (int i = 0; i < NRT - 1; i++) {
        seglen[i] = hypotf(RT[i + 1][0] - RT[i][0], RT[i + 1][1] - RT[i][1]);
        total += seglen[i];
    }
    uint16_t anchor = 1;
    float hd = 0;
    for (;;) {
        send_map(anchor);
        for (float s = 0; s <= total; s += V * 0.2f) {
            int i = 0;
            float acc = 0;
            while (i < NRT - 2 && s > acc + seglen[i]) acc += seglen[i++];
            float u = (s - acc) / seglen[i];
            float x = RT[i][0] + (RT[i + 1][0] - RT[i][0]) * u, y = RT[i][1] + (RT[i + 1][1] - RT[i][1]) * u;
            float want = atan2f(RT[i + 1][0] - RT[i][0], RT[i + 1][1] - RT[i][1]) * 180 / (float)M_PI;
            float d = fmodf(want - hd + 540, 360) - 180;
            hd += fabsf(d) < 15 ? d : (d > 0 ? 15 : -15); /* quay mượt ở góc */
            hd = fmodf(hd + 360, 360);
            uint8_t *p = s_msg;
            *p++ = NAV_POS;
            p = w16(p, anchor);
            p = w16(p, (int)(x * 10));
            p = w16(p, (int)(y * 10));
            p = w16(p, (int)(hd * 10));
            p = w16(p, (int)(V * 100));
            *p++ = 5;
            send_msg(s_msg, p - s_msg);
            if (((int)(s / (V * 0.2f))) % 5 == 0) {
                float turn = seglen[0];
                bool before = s < turn;
                p = s_msg;
                *p++ = NAV_MANEUVER;
                *p++ = before ? 5 : 10;
                p = w16(p, (int)(before ? turn - s : total - s));
                p = w32(p, (int32_t)(total - s));
                p = w16(p, (int)((total - s) / V));
                const char *nm = before ? "Nguyen Hue" : "Le Loi";
                memcpy(p, nm, strlen(nm));
                p += strlen(nm);
                send_msg(s_msg, p - s_msg);
            }
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        anchor = anchor == 1 ? 2 : 1; /* vòng sau gửi lại bản đồ với anchor mới: thử đổi 2 lớp */
    }
}

void nav_demo_start(void)
{
#ifdef CONFIG_NAV_DEMO
    s_on = true;
#endif
    if (cyd_cfg_int("nav_demo", 0)) s_on = true;
    if (s_on) xTaskCreate(demo_task, "navdemo", 4096, NULL, 4, NULL);
}
