/*
 * comm: công cụ UART / CAN (TWAI) / I2C scan cho CYD.
 * Chân dùng chung (chỉ 1 chế độ chạy tại một thời điểm, đổi tab = đổi chế độ):
 *   UART : TX = IO22, RX = IO27 (hoặc IO35 chỉ nghe)
 *   CAN  : TWAI TX = IO22 -> SN65HVD230 D, TWAI RX = IO27 <- SN65HVD230 R
 *   I2C  : SCL = IO22, SDA = IO27 (pull-up nội ~45k, nên thêm 4k7 ngoài)
 * Nút "PC": chuyển tiếp qua cổng USB (UART0/CH340) về máy tính:
 *   UART : cầu nối trong suốt 2 chiều (PC <-> thiết bị)
 *   CAN  : giao thức slcan/Lawicel (Linux: slcand -> can0; SavvyCAN, python-can...)
 *   Khi bật, log ESP bị tắt để không lẫn vào dữ liệu.
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "cyd.h"
#include "cyd_link.h"
#include "cyd_settings.h"
#include "driver/gpio.h"
#include "driver/i2c.h"
#include "driver/twai.h"
#include "driver/uart.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/task.h"

#define PIN_A CYD_IO22 /* UART TX / CAN TX / I2C SCL */
#define PIN_B CYD_IO27 /* UART RX / CAN RX / I2C SDA */
#define UARTN UART_NUM_1
#define PCU UART_NUM_0 /* USB-serial CH340 */
#define CON_MAX 3000

typedef enum { MODE_NONE, MODE_UART, MODE_CAN, MODE_I2C } mode_t_;

static const char *TAG = "comm";
static volatile mode_t_ s_mode = MODE_NONE;
static volatile bool s_worker_busy; /* đang dò baud/bitrate */
static RingbufHandle_t s_rb;
static char s_con[CON_MAX + 1];
static size_t s_con_len;

/* widgets */
static lv_obj_t *s_tv, *s_status, *s_kb;
static lv_obj_t *s_uart_con, *s_uart_lbl, *s_uart_baud, *s_uart_rx35, *s_uart_in, *s_uart_crlf;
static lv_obj_t *s_can_con, *s_can_lbl, *s_can_rate, *s_can_id, *s_can_mask, *s_can_listen, *s_can_in;
static lv_obj_t *s_i2c_lbl;
static volatile bool s_pc; /* đang chuyển tiếp về PC */
static int s_pc_baud = 115200;
static volatile bool s_pc_flush;
static lv_obj_t *s_pc_btn; /* pc_task xả buffer UART0 */

static const int BAUDS[] = {9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600};
#define NBAUD (sizeof BAUDS / sizeof BAUDS[0])
static const int RATES[] = {25, 50, 100, 125, 250, 500, 800, 1000}; /* kbit/s */
#define NRATE (sizeof RATES / sizeof RATES[0])

/* ---------- console (in từ mọi task, LVGL timer đổ ra label) ---------- */
static void con_out(const char *fmt, ...)
{
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n >= (int)sizeof buf) n = sizeof buf - 1;
    xRingbufferSend(s_rb, buf, n, 0);
    cyd_log_write(buf, n);
}

static void set_status(const char *fmt, ...)
{
    char buf[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (cyd_lock(500)) {
        lv_label_set_text(s_status, buf);
        cyd_unlock();
    }
    cyd_log_printf("# %s", buf);
}

static lv_obj_t *active_label(void)
{
    uint16_t t = lv_tabview_get_tab_act(s_tv);
    return t == 0 ? s_uart_lbl : t == 1 ? s_can_lbl : s_i2c_lbl;
}

static void con_clear(void)
{
    if (!cyd_lock(500)) return;
    s_con_len = 0;
    s_con[0] = 0;
    lv_label_set_text_static(s_uart_lbl, s_con);
    lv_label_set_text_static(s_can_lbl, s_con);
    lv_label_set_text_static(s_i2c_lbl, s_con);
    cyd_unlock();
}

static void con_timer(lv_timer_t *t)
{
    size_t n;
    bool changed = false;
    char *p;
    while ((p = xRingbufferReceiveUpTo(s_rb, &n, 0, 512)) != NULL) {
        if (s_con_len + n > CON_MAX) { /* cắt bớt phần đầu */
            size_t drop = s_con_len + n - CON_MAX + 500;
            if (drop > s_con_len) drop = s_con_len;
            memmove(s_con, s_con + drop, s_con_len - drop);
            s_con_len -= drop;
        }
        memcpy(s_con + s_con_len, p, n);
        s_con_len += n;
        s_con[s_con_len] = 0;
        vRingbufferReturnItem(s_rb, p);
        changed = true;
    }
    if (changed) {
        lv_obj_t *l = active_label();
        lv_label_set_text_static(l, s_con);
        lv_obj_scroll_to_y(lv_obj_get_parent(l), LV_COORD_MAX, LV_ANIM_OFF);
    }
}

/* ---------- dừng mọi driver, trả chân về GPIO ---------- */
static TaskHandle_t s_rx_task;

static void stop_all(void)
{
    mode_t_ m = s_mode;
    s_mode = MODE_NONE;
    if (s_rx_task) {
        vTaskDelay(pdMS_TO_TICKS(150)); /* task rx tự thoát khi s_mode đổi */
        s_rx_task = NULL;
    }
    if (m == MODE_UART) uart_driver_delete(UARTN);
    if (m == MODE_CAN) {
        twai_stop();
        twai_driver_uninstall();
    }
    if (m == MODE_I2C) i2c_driver_delete(I2C_NUM_0);
    gpio_reset_pin(PIN_A);
    gpio_reset_pin(PIN_B);
}

/* ---------- PC (USB) ---------- */
static void pc_write(const void *d, size_t n)
{
    if (s_pc) uart_write_bytes(PCU, d, n);
}

/* frame -> slcan: tIIILDD.. / TIIIIIIIILDD.. / rIIIL / RIIIIIIIIL + CR */
static void slcan_frame(const twai_message_t *m)
{
    if (!s_pc) return;
    char b[40];
    int o = m->extd ? sprintf(b, "%c%08X%d", m->rtr ? 'R' : 'T', (unsigned)m->identifier, m->data_length_code)
                    : sprintf(b, "%c%03X%d", m->rtr ? 'r' : 't', (unsigned)m->identifier, m->data_length_code);
    if (!m->rtr)
        for (int i = 0; i < m->data_length_code && i < 8; i++) o += sprintf(b + o, "%02X", m->data[i]);
    b[o++] = '\r';
    pc_write(b, o);
}

/* ---------- UART ---------- */
static int uart_rx_pin(void) { return lv_obj_has_state(s_uart_rx35, LV_STATE_CHECKED) ? CYD_IO35 : PIN_B; }

static esp_err_t uart_start(int baud)
{
    uart_config_t c = {.baud_rate = baud,
                       .data_bits = UART_DATA_8_BITS,
                       .parity = UART_PARITY_DISABLE,
                       .stop_bits = UART_STOP_BITS_1,
                       .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
                       .source_clk = UART_SCLK_APB};
    esp_err_t e = uart_driver_install(UARTN, 2048, 1024, 0, NULL, 0);
    if (e != ESP_OK) return e;
    uart_param_config(UARTN, &c);
    uart_set_pin(UARTN, PIN_A, uart_rx_pin(), UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    return ESP_OK;
}

static void uart_rx_task(void *arg)
{
    uint8_t buf[128];
    char out[160];
    while (s_mode == MODE_UART) {
        int n = uart_read_bytes(UARTN, buf, sizeof buf, pdMS_TO_TICKS(50));
        if (n <= 0) continue;
        pc_write(buf, n);
        int o = 0;
        for (int i = 0; i < n; i++) {
            uint8_t ch = buf[i];
            if (o > (int)sizeof out - 6) {
                out[o] = 0;
                con_out("%s", out);
                o = 0;
            }
            if (ch == '\n' || ch == '\t' || (ch >= 32 && ch < 127)) out[o++] = ch;
            else if (ch != '\r') o += sprintf(out + o, "\\x%02X", ch);
        }
        out[o] = 0;
        if (o) con_out("%s", out);
    }
    vTaskDelete(NULL);
}

/* Dò baud: thử từng tốc độ, chấm điểm theo tỉ lệ ký tự in được. */
static int uart_autobaud(void)
{
    int best = 0, best_score = -1;
    uint8_t buf[256];
    for (int i = NBAUD - 1; i >= 0; i--) {
        set_status("Auto baud: thu %d ...", BAUDS[i]);
        uart_set_baudrate(UARTN, BAUDS[i]);
        uart_flush_input(UARTN);
        int n = uart_read_bytes(UARTN, buf, sizeof buf, pdMS_TO_TICKS(400));
        if (n < 8) continue;
        int good = 0;
        for (int k = 0; k < n; k++)
            if (buf[k] == '\r' || buf[k] == '\n' || (buf[k] >= 32 && buf[k] < 127)) good++;
        int score = good * 100 / n;
        ESP_LOGI(TAG, "baud %d: %d bytes, %d%%", BAUDS[i], n, score);
        if (score > best_score) {
            best_score = score;
            best = BAUDS[i];
        }
        if (score >= 98) break;
    }
    return best_score >= 80 ? best : 0;
}

static void uart_worker(void *arg)
{
    int sel = (int)(intptr_t)arg; /* index dropdown: 0 = Auto */
    stop_all();
    con_clear();
    int baud = sel > 0 ? BAUDS[sel - 1] : 115200;
    if (uart_start(baud) != ESP_OK) {
        set_status("UART loi khoi tao");
        goto out;
    }
    s_mode = MODE_UART;
    if (sel == 0) {
        int b = uart_autobaud();
        if (!b) {
            set_status("Auto baud: khong do duoc (can co du lieu)");
            b = 115200;
        }
        baud = b;
        uart_set_baudrate(UARTN, baud);
        if (cyd_lock(500)) {
            for (int i = 0; i < (int)NBAUD; i++)
                if (BAUDS[i] == baud) lv_dropdown_set_selected(s_uart_baud, i + 1);
            cyd_unlock();
        }
    }
    set_status("UART %d 8N1  TX=IO22 RX=IO%d", baud, uart_rx_pin());
    xTaskCreate(uart_rx_task, "urx", 3072, NULL, 6, &s_rx_task);
out:
    s_worker_busy = false;
    vTaskDelete(NULL);
}

static void uart_apply_cb(lv_event_t *e)
{
    if (s_worker_busy) return;
    s_worker_busy = true;
    xTaskCreate(uart_worker, "uwk", 4096, (void *)(intptr_t)lv_dropdown_get_selected(s_uart_baud), 5, NULL);
}

static void uart_send_cb(lv_event_t *e)
{
    if (s_mode != MODE_UART) return;
    const char *t = lv_textarea_get_text(s_uart_in);
    uart_write_bytes(UARTN, t, strlen(t));
    if (lv_obj_has_state(s_uart_crlf, LV_STATE_CHECKED)) uart_write_bytes(UARTN, "\r\n", 2);
    con_out("\n> %s\n", t);
    lv_textarea_set_text(s_uart_in, "");
}

/* ---------- CAN ---------- */
static twai_timing_config_t can_timing(int kbps)
{
    switch (kbps) {
    case 25: return (twai_timing_config_t)TWAI_TIMING_CONFIG_25KBITS();
    case 50: return (twai_timing_config_t)TWAI_TIMING_CONFIG_50KBITS();
    case 100: return (twai_timing_config_t)TWAI_TIMING_CONFIG_100KBITS();
    case 125: return (twai_timing_config_t)TWAI_TIMING_CONFIG_125KBITS();
    case 250: return (twai_timing_config_t)TWAI_TIMING_CONFIG_250KBITS();
    case 800: return (twai_timing_config_t)TWAI_TIMING_CONFIG_800KBITS();
    case 1000: return (twai_timing_config_t)TWAI_TIMING_CONFIG_1MBITS();
    default: return (twai_timing_config_t)TWAI_TIMING_CONFIG_500KBITS();
    }
}

static esp_err_t can_start(int kbps, bool listen, uint32_t id, uint32_t mask)
{
    twai_general_config_t g =
        TWAI_GENERAL_CONFIG_DEFAULT(PIN_A, PIN_B, listen ? TWAI_MODE_LISTEN_ONLY : TWAI_MODE_NORMAL);
    g.rx_queue_len = 32;
    /* ngắt mức 1 đã hết (UART0/1, SPI màn + SD, timer...) -> cho phép mức 1-3 */
    g.intr_flags = ESP_INTR_FLAG_LOWMED;
    twai_timing_config_t t = can_timing(kbps);
    twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
    if (mask) { /* bộ lọc đơn: bit mask = 1 -> phải khớp */
        f.single_filter = true;
        if (id > 0x7FF || mask > 0x7FF) { /* ID mở rộng 29 bit */
            f.acceptance_code = id << 3;
            f.acceptance_mask = ~(mask << 3);
        } else {
            f.acceptance_code = id << 21;
            f.acceptance_mask = ~(mask << 21);
        }
    }
    esp_err_t e = twai_driver_install(&g, &t, &f);
    if (e == ESP_OK) e = twai_start();
    return e;
}

static void can_print(const twai_message_t *m, const char *dir)
{
    char line[96];
    int o = snprintf(line, sizeof line, "%s %s%0*X [%d]", dir, m->extd ? "x" : "", m->extd ? 8 : 3,
                     (unsigned)m->identifier, m->data_length_code);
    if (m->rtr) o += snprintf(line + o, sizeof line - o, " RTR");
    else
        for (int i = 0; i < m->data_length_code && i < 8; i++)
            o += snprintf(line + o, sizeof line - o, " %02X", m->data[i]);
    con_out("%s\n", line);
}

static void can_rx_task(void *arg)
{
    twai_message_t m;
    while (s_mode == MODE_CAN) {
        if (twai_receive(&m, pdMS_TO_TICKS(50)) == ESP_OK) {
            can_print(&m, "RX");
            slcan_frame(&m);
        }
    }
    vTaskDelete(NULL);
}

/* Dò bitrate: nghe (listen-only, không ACK/không phá bus) ở từng tốc độ,
 * nhận được frame hợp lệ mà không lỗi bus -> đúng tốc độ. */
static int can_autobaud(void)
{
    for (int i = NRATE - 1; i >= 0; i--) {
        set_status("Auto bitrate: thu %dk ...", RATES[i]);
        if (can_start(RATES[i], true, 0, 0) != ESP_OK) continue;
        twai_message_t m;
        bool ok = twai_receive(&m, pdMS_TO_TICKS(600)) == ESP_OK;
        twai_status_info_t st;
        twai_get_status_info(&st);
        twai_stop();
        twai_driver_uninstall();
        ESP_LOGI(TAG, "%dk: rx=%d buserr=%u", RATES[i], ok, (unsigned)st.bus_error_count);
        if (ok && st.bus_error_count == 0) return RATES[i];
    }
    return 0;
}

static void can_worker(void *arg)
{
    int sel = (int)(intptr_t)arg; /* 0 = Auto */
    stop_all();
    con_clear();
    int kbps = sel > 0 ? RATES[sel - 1] : 0;
    if (!kbps) {
        kbps = can_autobaud();
        if (!kbps) {
            set_status("Auto bitrate: khong thay frame nao");
            goto out;
        }
        if (cyd_lock(500)) {
            for (int i = 0; i < (int)NRATE; i++)
                if (RATES[i] == kbps) lv_dropdown_set_selected(s_can_rate, i + 1);
            cyd_unlock();
        }
    }
    bool listen = false;
    uint32_t id = 0, mask = 0;
    if (cyd_lock(500)) {
        listen = lv_obj_has_state(s_can_listen, LV_STATE_CHECKED);
        id = strtoul(lv_textarea_get_text(s_can_id), NULL, 16);
        mask = strtoul(lv_textarea_get_text(s_can_mask), NULL, 16);
        cyd_unlock();
    }
    esp_err_t e = can_start(kbps, listen, id, mask);
    if (e != ESP_OK) {
        set_status("CAN loi: %s", esp_err_to_name(e));
        goto out;
    }
    s_mode = MODE_CAN;
    if (mask) set_status("CAN %dk%s filter %X/%X", kbps, listen ? " listen" : "", id, mask);
    else set_status("CAN %dk%s  TX=IO22 RX=IO27", kbps, listen ? " listen" : "");
    xTaskCreate(can_rx_task, "crx", 3072, NULL, 6, &s_rx_task);
out:
    s_worker_busy = false;
    vTaskDelete(NULL);
}

static void can_apply_cb(lv_event_t *e)
{
    if (s_worker_busy) return;
    s_worker_busy = true;
    xTaskCreate(can_worker, "cwk", 4096, (void *)(intptr_t)lv_dropdown_get_selected(s_can_rate), 5, NULL);
}

/* Cú pháp kiểu cansend: 123#DEADBEEF, 1ABCDEF0#01 (ID > 3 ký tự = mở rộng), 123#R = RTR */
static void can_send_cb(lv_event_t *e)
{
    if (s_mode != MODE_CAN) {
        set_status("Bam Start truoc");
        return;
    }
    const char *t = lv_textarea_get_text(s_can_in);
    const char *h = strchr(t, '#');
    if (!h) {
        set_status("Sai cu phap: ID#DATA");
        return;
    }
    twai_message_t m = {0};
    m.identifier = strtoul(t, NULL, 16);
    m.extd = (h - t) > 3;
    h++;
    if (toupper((unsigned char)*h) == 'R') m.rtr = 1;
    else
        while (isxdigit((unsigned char)h[0]) && isxdigit((unsigned char)h[1]) && m.data_length_code < 8) {
            char b[3] = {h[0], h[1], 0};
            m.data[m.data_length_code++] = strtoul(b, NULL, 16);
            h += 2;
            if (*h == '.' || *h == ' ') h++;
        }
    esp_err_t r = twai_transmit(&m, pdMS_TO_TICKS(100));
    if (r == ESP_OK) can_print(&m, "TX");
    else set_status("TX loi: %s", esp_err_to_name(r));
}

static void pc_enable(bool on);
/* ---------- slcan từ PC ---------- */
static int s_slc_kbps = 500;

/* Mở CAN theo lệnh PC (O = normal, L = listen-only) */
static bool pc_can_open(int kbps, bool listen)
{
    if (s_worker_busy) return false;
    stop_all();
    if (can_start(kbps, listen, 0, 0) != ESP_OK) return false;
    s_mode = MODE_CAN;
    xTaskCreate(can_rx_task, "crx", 3072, NULL, 6, &s_rx_task);
    if (cyd_lock(300)) {
        for (int i = 0; i < (int)NRATE; i++)
            if (RATES[i] == kbps) lv_dropdown_set_selected(s_can_rate, i + 1);
        if (listen) lv_obj_add_state(s_can_listen, LV_STATE_CHECKED);
        else lv_obj_clear_state(s_can_listen, LV_STATE_CHECKED);
        cyd_unlock();
    }
    set_status("PC slcan: CAN %dk%s", kbps, listen ? " listen" : "");
    return true;
}

static bool slcan_tx(const char *l)
{
    if (s_mode != MODE_CAN) return false;
    bool ext = l[0] == 'T' || l[0] == 'R', rtr = l[0] == 'r' || l[0] == 'R';
    int idlen = ext ? 8 : 3;
    size_t len = strlen(l);
    if (len < (size_t)idlen + 2) return false;
    char tmp[9] = {0};
    memcpy(tmp, l + 1, idlen);
    twai_message_t m = {0};
    m.identifier = strtoul(tmp, NULL, 16);
    m.extd = ext;
    m.rtr = rtr;
    m.data_length_code = l[1 + idlen] - '0';
    if (m.data_length_code > 8) return false;
    if (!rtr) {
        if (len < (size_t)idlen + 2 + m.data_length_code * 2) return false;
        for (int i = 0; i < m.data_length_code; i++) {
            char b[3] = {l[2 + idlen + i * 2], l[3 + idlen + i * 2], 0};
            m.data[i] = strtoul(b, NULL, 16);
        }
    }
    if (twai_transmit(&m, pdMS_TO_TICKS(50)) != ESP_OK) return false;
    can_print(&m, "TX");
    return true;
}

static void slcan_cmd(const char *l)
{
    static const int S_RATES[] = {0, 20, 50, 100, 125, 250, 500, 800, 1000}; /* S0..S8, S0=10k không hỗ trợ */
    bool ok = true;
    switch (l[0]) {
    case 'S': {
        int i = l[1] - '0';
        ok = i >= 1 && i <= 8 && (i != 1); /* 20k chưa có timing */
        if (ok) s_slc_kbps = S_RATES[i];
        break;
    }
    case 'O': ok = pc_can_open(s_slc_kbps, false); break;
    case 'L': ok = pc_can_open(s_slc_kbps, true); break;
    case 'C':
        if (s_mode == MODE_CAN) stop_all();
        set_status("PC slcan: dong CAN");
        break;
    case 't': case 'T': case 'r': case 'R':
        ok = slcan_tx(l);
        if (ok) pc_write(l[0] == 't' || l[0] == 'r' ? "z" : "Z", 1);
        break;
    case 'V': pc_write("V1013", 5); break;
    case 'N': pc_write("NCYD1", 5); break;
    case 'F': pc_write("F00", 3); break;
    case 'Z': case 'X': case 'M': case 'm': case 'W': case 'Q': case 'U': break;
    default: ok = false;
    }
    pc_write(ok ? "\r" : "\a", 1);
}

static void pc_task(void *arg)
{
    uint8_t buf[128];
    char line[40];
    int ln = 0;
    for (;;) {
        if (!s_pc && !s_pc_flush) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }   /* UART0 thuộc cyd_link khi PC tắt */
        int n = uart_read_bytes(PCU, buf, sizeof buf, pdMS_TO_TICKS(20));
        if (s_pc_flush) {
            s_pc_flush = false;
            uart_flush_input(PCU);
            ln = 0;
            continue;
        }
        if (n <= 0 || !s_pc) continue;
        if (s_mode == MODE_UART) { /* cầu nối trong suốt */
            uart_write_bytes(UARTN, buf, n);
            continue;
        }
        for (int i = 0; i < n; i++) { /* còn lại: lệnh slcan, kết thúc bằng CR */
            char c = buf[i];
            if (c == '\r' || c == '\n') {
                if (ln) {
                    line[ln] = 0;
                    slcan_cmd(line);
                }
                ln = 0;
            } else if (ln < (int)sizeof line - 1) {
                line[ln++] = c;
            }
        }
    }
}



/* Gọi từ task UI: không đụng UART0 ở đây (pc_task đang giữ nó trong uart_read_bytes
 * -> uart_flush_input sẽ chặn cả UI). pc_task tự xả buffer khi thấy cờ. */
static int log_null(const char *fmt, va_list ap) { return 0; }

static void pc_enable(bool on)
{
    static vprintf_like_t old_log;
    if (on && !s_pc) {
        cyd_link_pause(true);                      /* link nhả UART0 cho cầu nối PC */
        uart_set_baudrate(PCU, s_pc_baud);
        s_pc_flush = true;
        old_log = esp_log_set_vprintf(log_null); /* log ESP đi chung UART0 -> chặn hết */
    }
    if (!on && s_pc) {
        if (old_log) esp_log_set_vprintf(old_log);
        uart_set_baudrate(PCU, 115200);
        cyd_link_pause(false);
    }
    s_pc = on;
    if (on) set_status("PC on (%d baud): UART=cau noi, CAN=slcan", s_pc_baud);
    else set_status("PC off");
}

/* Nhớ trạng thái qua reset: mở cổng serial trên PC (DTR/RTS) thường reset board */
static void pc_save(bool on) { cyd_set_put_i("comm", "pc2", on); }

static bool pc_saved(void) { return cyd_set_get_i("comm", "pc2", 0) != 0; }

static void pc_toggle_cb(lv_event_t *e)
{
    bool on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    pc_save(on);
    pc_enable(on);
}

/* ---------- I2C ---------- */
static void i2c_worker(void *arg)
{
    stop_all();
    con_clear();
    i2c_config_t c = {.mode = I2C_MODE_MASTER,
                      .sda_io_num = PIN_B,
                      .scl_io_num = PIN_A,
                      .sda_pullup_en = GPIO_PULLUP_ENABLE,
                      .scl_pullup_en = GPIO_PULLUP_ENABLE,
                      .master.clk_speed = 100000};
    i2c_param_config(I2C_NUM_0, &c);
    if (i2c_driver_install(I2C_NUM_0, I2C_MODE_MASTER, 0, 0, 0) != ESP_OK) {
        set_status("I2C loi khoi tao");
        goto out;
    }
    s_mode = MODE_I2C;
    set_status("I2C scan SDA=IO27 SCL=IO22 100kHz ...");
    int found = 0;
    con_out("     0  1  2  3  4  5  6  7  8  9  A  B  C  D  E  F\n");
    for (int row = 0; row < 8; row++) {
        char line[64];
        int o = sprintf(line, "%02X:", row * 16);
        for (int col = 0; col < 16; col++) {
            int a = row * 16 + col;
            if (a < 0x08 || a > 0x77) {
                o += sprintf(line + o, "   ");
                continue;
            }
            i2c_cmd_handle_t cmd = i2c_cmd_link_create();
            i2c_master_start(cmd);
            i2c_master_write_byte(cmd, (a << 1) | I2C_MASTER_WRITE, true);
            i2c_master_stop(cmd);
            esp_err_t r = i2c_master_cmd_begin(I2C_NUM_0, cmd, pdMS_TO_TICKS(20));
            i2c_cmd_link_delete(cmd);
            if (r == ESP_OK) {
                o += sprintf(line + o, " %02X", a);
                found++;
            } else {
                o += sprintf(line + o, " --");
            }
        }
        con_out("%s\n", line);
    }
    set_status("I2C: tim thay %d thiet bi", found);
out:
    s_worker_busy = false;
    vTaskDelete(NULL);
}

static void i2c_scan_cb(lv_event_t *e)
{
    if (s_worker_busy) return;
    s_worker_busy = true;
    xTaskCreate(i2c_worker, "iwk", 4096, NULL, 5, NULL);
}

/* ---------- UI ---------- */
static void ta_focus_cb(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    lv_obj_t *ta = lv_event_get_target(e);
    if (c == LV_EVENT_FOCUSED || c == LV_EVENT_CLICKED) {
        lv_keyboard_set_textarea(s_kb, ta);
        lv_obj_clear_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_kb);
    } else if (c == LV_EVENT_DEFOCUSED || c == LV_EVENT_READY || c == LV_EVENT_CANCEL) {
        lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
        if (c == LV_EVENT_READY && ta == s_uart_in) uart_send_cb(e);
        if (c == LV_EVENT_READY && ta == s_can_in) can_send_cb(e);
    }
}

static lv_obj_t *mk_ta(lv_obj_t *p, const char *ph, int w)
{
    lv_obj_t *ta = lv_textarea_create(p);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_placeholder_text(ta, ph);
    lv_obj_set_width(ta, w);
    lv_obj_add_event_cb(ta, ta_focus_cb, LV_EVENT_ALL, NULL);
    return ta;
}

static lv_obj_t *mk_btn(lv_obj_t *p, const char *txt, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_btn_create(p);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

static lv_obj_t *mk_check(lv_obj_t *p, const char *txt)
{
    lv_obj_t *c = lv_checkbox_create(p);
    lv_checkbox_set_text(c, txt);
    return c;
}

/* Khung console cuộn được, trả về label bên trong */
static lv_obj_t *mk_console(lv_obj_t *p, lv_obj_t **cont)
{
    lv_obj_t *c = lv_obj_create(p);
    lv_obj_set_width(c, lv_pct(100));
    lv_obj_set_flex_grow(c, 1);
    lv_obj_set_style_pad_all(c, 2, 0);
    lv_obj_set_style_bg_color(c, lv_color_black(), 0);
    lv_obj_t *l = lv_label_create(c);
    lv_obj_set_width(l, lv_pct(100));
    lv_obj_set_style_text_font(l, &lv_font_montserrat_12, 0);
    lv_label_set_text_static(l, "");
    if (cont) *cont = c;
    return l;
}

static lv_obj_t *mk_row(lv_obj_t *p)
{
    lv_obj_t *r = lv_obj_create(p);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 4, 0);
    return r;
}

static void tab_setup(lv_obj_t *t)
{
    lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(t, 3, 0);
    lv_obj_set_style_pad_row(t, 3, 0);
}

static void tab_changed_cb(lv_event_t *e)
{
    /* đổi tab = nhả chân của chế độ cũ (chân IO22/IO27 dùng chung) */
    if (s_worker_busy) return;
    stop_all();
    con_clear();
    static const char *hint[] = {"CN1: TX=IO22 RX=IO27 (P3: IO35 nghe) - Start", "CN1: IO22->SN65 D, IO27<-SN65 R, 3V3 - Go",
                                 "CN1: SDA=IO27 SCL=IO22 3V3 - Scan"};
    lv_label_set_text(s_status, hint[lv_tabview_get_tab_act(s_tv)]);
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_scr_act();
    cyd_launcher_button(scr);
    s_status = lv_label_create(scr);
    lv_obj_set_width(s_status, CYD_HRES - 104 - 50);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_font(s_status, &lv_font_montserrat_12, 0);
    lv_obj_align(s_status, LV_ALIGN_TOP_LEFT, 102, 9);

    /* Nút bật chuyển tiếp về PC qua USB */
    lv_obj_t *pc = s_pc_btn = lv_btn_create(scr);
    lv_obj_add_flag(pc, LV_OBJ_FLAG_CHECKABLE);
    lv_obj_set_size(pc, 46, 28);
    lv_obj_align(pc, LV_ALIGN_TOP_RIGHT, -2, 2);
    lv_obj_t *pl = lv_label_create(pc);
    lv_label_set_text(pl, LV_SYMBOL_USB);
    lv_obj_center(pl);
    lv_obj_add_event_cb(pc, pc_toggle_cb, LV_EVENT_VALUE_CHANGED, NULL);

    s_tv = lv_tabview_create(scr, LV_DIR_TOP, 26);
    lv_obj_set_size(s_tv, CYD_HRES, CYD_VRES - 32);
    lv_obj_align(s_tv, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_event_cb(s_tv, tab_changed_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_clear_flag(lv_tabview_get_content(s_tv), LV_OBJ_FLAG_SCROLLABLE); /* không vuốt đổi tab */

    /* UART */
    lv_obj_t *t = lv_tabview_add_tab(s_tv, "UART");
    tab_setup(t);
    lv_obj_t *r = mk_row(t);
    s_uart_baud = lv_dropdown_create(r);
    lv_dropdown_set_options(s_uart_baud, "Auto\n9600\n19200\n38400\n57600\n115200\n230400\n460800\n921600");
    lv_dropdown_set_selected(s_uart_baud, 5);
    lv_obj_set_width(s_uart_baud, 100);
    s_uart_rx35 = mk_check(r, "RX=IO35");
    mk_btn(r, "Start", uart_apply_cb);
    s_uart_lbl = mk_console(t, &s_uart_con);
    r = mk_row(t);
    s_uart_in = mk_ta(r, "lenh...", 180);
    s_uart_crlf = mk_check(r, "CRLF");
    lv_obj_add_state(s_uart_crlf, LV_STATE_CHECKED);
    mk_btn(r, LV_SYMBOL_RIGHT, uart_send_cb);

    /* CAN */
    t = lv_tabview_add_tab(s_tv, "CAN");
    tab_setup(t);
    r = mk_row(t);
    s_can_rate = lv_dropdown_create(r);
    lv_dropdown_set_options(s_can_rate, "Auto\n25k\n50k\n100k\n125k\n250k\n500k\n800k\n1M");
    lv_dropdown_set_selected(s_can_rate, 6);
    lv_obj_set_width(s_can_rate, 82);
    s_can_id = mk_ta(r, "ID", 56);
    s_can_mask = mk_ta(r, "mask", 56);
    s_can_listen = mk_check(r, "L");
    lv_obj_add_state(s_can_listen, LV_STATE_CHECKED);
    mk_btn(r, "Go", can_apply_cb);
    s_can_lbl = mk_console(t, &s_can_con);
    r = mk_row(t);
    s_can_in = mk_ta(r, "123#DEADBEEF", 250);
    mk_btn(r, LV_SYMBOL_RIGHT, can_send_cb);

    /* I2C */
    t = lv_tabview_add_tab(s_tv, "I2C");
    tab_setup(t);
    r = mk_row(t);
    mk_btn(r, "Scan", i2c_scan_cb);
    lv_obj_t *l = lv_label_create(r);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_12, 0);
    lv_label_set_text(l, "CN1: SDA=IO27 SCL=IO22, 4k7");
    s_i2c_lbl = mk_console(t, NULL);

    s_kb = lv_keyboard_create(scr);
    lv_obj_set_size(s_kb, CYD_HRES, 120);
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_kb, ta_focus_cb, LV_EVENT_ALL, NULL);

    lv_timer_create(con_timer, 100, NULL);
    tab_changed_cb(NULL);
}

void app_main(void)
{
    s_rb = xRingbufferCreate(4096, RINGBUF_TYPE_BYTEBUF);
    ESP_ERROR_CHECK(cyd_init("comm"));
    /* USB-serial (UART0): baud lấy từ config {"comm": {"pc_baud": 921600}} */
    s_pc_baud = cyd_cfg_int("pc_baud", 115200);
    ESP_ERROR_CHECK(cyd_link_start(&(cyd_link_cfg_t){.id = "comm"}));   /* cài driver UART0; PC bật cầu nối thì link tạm dừng */
    xTaskCreate(pc_task, "pc", 4096, NULL, 6, NULL);
    cyd_lock(-1);
    build_ui();
    cyd_unlock();
    /* khôi phục nút USB sau build_ui (s_pc_btn phải tồn tại) */
    if (pc_saved()) {
        cyd_lock(-1);
        lv_obj_add_state(s_pc_btn, LV_STATE_CHECKED);
        cyd_unlock();
        pc_enable(true);
    }
    /* Mặc định từ config.json: {"comm": {"uart_baud": 115200}} */
    int b = cyd_cfg_int("uart_baud", 115200);
    for (int i = 0; i < (int)NBAUD; i++)
        if (BAUDS[i] == b && cyd_lock(500)) {
            lv_dropdown_set_selected(s_uart_baud, i + 1);
            cyd_unlock();
        }
}
