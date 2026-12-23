/* XPT2046 bit-bang: CYD nối touch vào chân riêng (25/32/39/33), không chung bus
 * với màn; VSPI dành cho thẻ SD nên đọc touch bằng GPIO (đủ nhanh cho UI).
 *
 * Độ chính xác:
 *  - mỗi lần đọc lấy 7 mẫu X/Y, dùng trung vị, bỏ lần đọc nếu các mẫu giữa lệch nhiều (nhiễu lúc chạm/nhả)
 *  - chống rung: cần 2 lần đọc hợp lệ liên tiếp mới tính là nhấn, 2 lần nhả liên tiếp mới tính là nhả
 *  - hiệu chỉnh 3 điểm (affine, xử lý cả xoay/lệch/co giãn), lưu NVS, dùng chung cho mọi tool */
#include "cyd.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "esp_log.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdlib.h>
#include <string.h>

#define NSAMP 7
#define MAX_SPREAD 80 /* chênh lệch tối đa giữa các mẫu giữa (đơn vị raw) */

static const char *TAG = "touch";
static int s_xmin, s_xmax, s_ymin, s_ymax, s_zmin;
static bool s_swap;
static bool s_cal_ok;
static float s_cal[6]; /* sx = c0*rx + c1*ry + c2 ; sy = c3*rx + c4*ry + c5 */
static volatile bool s_calibrating;

static uint16_t xpt_xfer(uint8_t cmd)
{
    for (int i = 7; i >= 0; i--) {
        gpio_set_level(CYD_TP_MOSI, (cmd >> i) & 1);
        gpio_set_level(CYD_TP_CLK, 1);
        esp_rom_delay_us(1);
        gpio_set_level(CYD_TP_CLK, 0);
        esp_rom_delay_us(1);
    }
    /* MOSI phải về 0 khi đọc: bit 1 trên DIN bị XPT2046 hiểu là START của lệnh mới */
    gpio_set_level(CYD_TP_MOSI, 0);
    uint16_t v = 0;
    for (int i = 0; i < 16; i++) {
        gpio_set_level(CYD_TP_CLK, 1);
        esp_rom_delay_us(1);
        v = (v << 1) | gpio_get_level(CYD_TP_MISO);
        gpio_set_level(CYD_TP_CLK, 0);
        esp_rom_delay_us(1);
    }
    return (v >> 3) & 0xFFF; /* bit 15 = busy, 14..3 = dữ liệu 12 bit */
}

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

/* Đọc toạ độ thô (rx = kênh X, ry = kênh Y của chip). Trả true nếu đang chạm và mẫu ổn định. */
static bool raw_read(int *rx, int *ry, bool *irq_low_out)
{
    /* PENIRQ xuống thấp khi có chạm (chỉ đúng khi chip ở power-down, tức trước khi chọn CS) */
    bool irq_low = gpio_get_level(CYD_TP_IRQ) == 0;
    if (irq_low_out) *irq_low_out = irq_low;
    if (!irq_low) return false;
    int xs[NSAMP], ys[NSAMP];
    gpio_set_level(CYD_TP_CS, 0);
    int z1 = xpt_xfer(0xB1); /* Z2 đọc không ổn định trên CYD nên chỉ dùng Z1 + PENIRQ */
    xpt_xfer(0xD1);          /* mẫu đầu sau khi bật driver hay lệch -> bỏ */
    for (int i = 0; i < NSAMP; i++) {
        xs[i] = xpt_xfer(0xD1);
        ys[i] = xpt_xfer(0x91);
    }
    xpt_xfer(0x90); /* về power-down, bật lại IRQ */
    gpio_set_level(CYD_TP_CS, 1);
    if (z1 <= s_zmin) return false;
    /* chạm lỏng / vừa nhả: PENIRQ đã lên lại -> mẫu cuối không tin được */
    if (gpio_get_level(CYD_TP_IRQ) != 0) return false;
    qsort(xs, NSAMP, sizeof(int), cmp_int);
    qsort(ys, NSAMP, sizeof(int), cmp_int);
    if (xs[NSAMP / 2] == 0 || ys[NSAMP / 2] == 0) return false;
    if (xs[NSAMP - 2] - xs[1] > MAX_SPREAD || ys[NSAMP - 2] - ys[1] > MAX_SPREAD) return false;
    *rx = xs[NSAMP / 2];
    *ry = ys[NSAMP / 2];
    return true;
}

static int map_clamp(int v, int a, int b, int out)
{
    int r = (v - a) * out / (b - a);
    return r < 0 ? 0 : (r >= out ? out - 1 : r);
}

static int clampi(int v, int hi) { return v < 0 ? 0 : (v >= hi ? hi - 1 : v); }

static void raw_to_screen(int rx, int ry, int *sx, int *sy)
{
    if (s_cal_ok) {
        *sx = clampi((int)(s_cal[0] * rx + s_cal[1] * ry + s_cal[2]), CYD_HRES);
        *sy = clampi((int)(s_cal[3] * rx + s_cal[4] * ry + s_cal[5]), CYD_VRES);
        return;
    }
    int x = rx, y = ry;
    if (s_swap) { int t = x; x = y; y = t; }
    *sx = map_clamp(x, s_xmin, s_xmax, CYD_HRES);
    *sy = map_clamp(y, s_ymin, s_ymax, CYD_VRES);
}

static void cal_load(void)
{
    nvs_handle_t h;
    size_t len = sizeof(s_cal);
    s_cal_ok = false;
    if (nvs_open("cyd_touch", NVS_READONLY, &h) == ESP_OK) {
        s_cal_ok = nvs_get_blob(h, "cal", s_cal, &len) == ESP_OK && len == sizeof(s_cal);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "hiệu chỉnh: %s", s_cal_ok ? "NVS" : "mặc định");
}

void cyd_touch_init(void)
{
    gpio_config_t out = {.pin_bit_mask = (1ULL << CYD_TP_CLK) | (1ULL << CYD_TP_MOSI) | (1ULL << CYD_TP_CS),
                         .mode = GPIO_MODE_OUTPUT};
    gpio_config(&out);
    gpio_config_t in = {.pin_bit_mask = (1ULL << CYD_TP_MISO) | (1ULL << CYD_TP_IRQ), .mode = GPIO_MODE_INPUT};
    gpio_config(&in);
    gpio_set_level(CYD_TP_CS, 1);
    gpio_set_level(CYD_TP_CLK, 0);
    /* Hiệu chỉnh mặc định (landscape, MADCTL 0x68, đo trên board thật); ghi đè bằng config.json.
     * Nếu đã chạy màn hiệu chỉnh thì dùng hệ số trong NVS. */
    s_xmin = cyd_cfg_int("touch_x_min", 300);
    s_xmax = cyd_cfg_int("touch_x_max", 3750);
    s_ymin = cyd_cfg_int("touch_y_min", 350);
    s_ymax = cyd_cfg_int("touch_y_max", 3150);
    s_swap = cyd_cfg_int("touch_swap_xy", 1) != 0;
    s_zmin = cyd_cfg_int("touch_z_min", 50);
    cal_load();
}

bool cyd_touch_calibrated(void) { return s_cal_ok; }

bool cyd_touch_held(int ms)
{
    for (int i = 0; i < ms / 10; i++) {
        if (gpio_get_level(CYD_TP_IRQ) != 0) return false;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return true;
}

void cyd_touch_read(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    (void)drv;
    static int lx, ly, n_press, n_rel;
    static bool pressed;
    int rx, ry;
    bool irq_low;
    if (s_calibrating) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    if (raw_read(&rx, &ry, &irq_low)) {
        n_rel = 0;
        int sx, sy;
        raw_to_screen(rx, ry, &sx, &sy);
        if (pressed) { /* làm mượt nhẹ khi đang giữ */
            lx = (lx + sx * 3) / 4;
            ly = (ly + sy * 3) / 4;
        } else {
            lx = sx;
            ly = sy;
        }
        if (++n_press >= 2) pressed = true;
    } else if (!irq_low) {
        n_press = 0;
        if (++n_rel >= 2) pressed = false;
    } /* PENIRQ thấp nhưng mẫu nhiễu: giữ nguyên trạng thái */
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    data->point.x = lx;
    data->point.y = ly;
}

/* ---- Màn hiệu chỉnh 3 điểm ---- */
static void wait_release(void)
{
    int up = 0;
    while (up < 10) {
        up = gpio_get_level(CYD_TP_IRQ) ? up + 1 : 0;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* Chờ chạm, lấy trung bình 20 mẫu ổn định, rồi chờ nhả */
static void sample_point(int *rx, int *ry)
{
    long sx = 0, sy = 0;
    int n = 0;
    while (n < 20) {
        int x, y;
        bool low;
        if (raw_read(&x, &y, &low)) {
            sx += x;
            sy += y;
            n++;
        } else if (!low) {
            n = 0;
            sx = sy = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    *rx = sx / n;
    *ry = sy / n;
    wait_release();
}

static float det3(float a, float b, float c, float d, float e, float f, float g, float h, float i)
{
    return a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
}

/* Giải [rx ry 1] * k = s cho 3 điểm (Cramer) */
static bool solve3(const int *rx, const int *ry, const int *s, float *k)
{
    float D = det3(rx[0], ry[0], 1, rx[1], ry[1], 1, rx[2], ry[2], 1);
    if (D > -1.0f && D < 1.0f) return false;
    k[0] = det3(s[0], ry[0], 1, s[1], ry[1], 1, s[2], ry[2], 1) / D;
    k[1] = det3(rx[0], s[0], 1, rx[1], s[1], 1, rx[2], s[2], 1) / D;
    k[2] = det3(rx[0], ry[0], s[0], rx[1], ry[1], s[1], rx[2], ry[2], s[2]) / D;
    return true;
}

static lv_obj_t *make_cross(lv_obj_t *scr, int x, int y)
{
    lv_obj_t *c = lv_obj_create(scr);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, 21, 21);
    lv_obj_set_pos(c, x - 10, y - 10);
    lv_obj_t *bars[2] = {lv_obj_create(c), lv_obj_create(c)};
    for (int i = 0; i < 2; i++) {
        lv_obj_remove_style_all(bars[i]);
        lv_obj_set_style_bg_opa(bars[i], LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(bars[i], lv_color_hex(0xff3030), 0);
    }
    lv_obj_set_size(bars[0], 21, 3);
    lv_obj_set_pos(bars[0], 0, 9);
    lv_obj_set_size(bars[1], 3, 21);
    lv_obj_set_pos(bars[1], 9, 0);
    return c;
}

bool cyd_touch_calibrate(void)
{
    static const int px[3] = {30, CYD_HRES - 30, CYD_HRES / 2};
    static const int py[3] = {30, CYD_VRES / 2, CYD_VRES - 30};
    int rx[3], ry[3];
    s_calibrating = true;
    wait_release();

    cyd_lock(-1);
    lv_obj_t *prev = lv_scr_act();
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_t *lbl = lv_label_create(scr);
    lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, -10);
    lv_scr_load(scr);
    cyd_unlock();

    for (int i = 0; i < 3; i++) {
        cyd_lock(-1);
        lv_label_set_text_fmt(lbl, "Hieu chinh cam ung %d/3\nCham giu vao dau +", i + 1);
        lv_obj_t *c = make_cross(scr, px[i], py[i]);
        cyd_unlock();
        sample_point(&rx[i], &ry[i]);
        cyd_lock(-1);
        lv_obj_del(c);
        cyd_unlock();
        ESP_LOGI(TAG, "cal %d: raw %d,%d -> %d,%d", i, rx[i], ry[i], px[i], py[i]);
    }

    float k[6];
    bool ok = solve3(rx, ry, px, k) && solve3(rx, ry, py, k + 3);
    if (ok) {
        memcpy(s_cal, k, sizeof(k));
        s_cal_ok = true;
        nvs_handle_t h;
        if (nvs_open("cyd_touch", NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_blob(h, "cal", s_cal, sizeof(s_cal));
            nvs_commit(h);
            nvs_close(h);
        }
        cyd_log_printf("touch cal %.4f %.4f %.1f %.4f %.4f %.1f", k[0], k[1], k[2], k[3], k[4], k[5]);
    }

    cyd_lock(-1);
    lv_label_set_text(lbl, ok ? "Da luu hieu chinh" : "Loi hieu chinh, thu lai");
    cyd_unlock();
    vTaskDelay(pdMS_TO_TICKS(800));
    cyd_lock(-1);
    lv_scr_load(prev);
    lv_obj_del(scr);
    cyd_unlock();
    s_calibrating = false;
    return ok;
}
