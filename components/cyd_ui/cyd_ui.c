/* cyd_ui: LVGL glue (flush, tick, task, khoá, theme) + cyd_init(). */
#include "cyd.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define DRAW_LINES CONFIG_CYD_UI_DRAW_LINES

static const char *TAG = "cyd_ui";
static SemaphoreHandle_t s_lv_mutex;

bool cyd_lock(int timeout_ms)
{
    TickType_t t = timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTakeRecursive(s_lv_mutex, t) == pdTRUE;
}

void cyd_unlock(void) { xSemaphoreGiveRecursive(s_lv_mutex); }

static void launcher_btn_cb(lv_event_t *e) { cyd_return_to_launcher(); }

lv_obj_t *cyd_launcher_button(lv_obj_t *parent)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, 96, 28);
    lv_obj_align(b, LV_ALIGN_TOP_LEFT, 2, 2);
    lv_obj_set_style_bg_color(b, lv_palette_main(LV_PALETTE_GREY), 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, LV_SYMBOL_LEFT " Launcher");
    lv_obj_center(l);
    lv_obj_add_event_cb(b, launcher_btn_cb, LV_EVENT_CLICKED, NULL);
    return b;
}

static void flush_cb(lv_disp_drv_t *drv, const lv_area_t *a, lv_color_t *px)
{
    static bool lit;
    cyd_lcd_draw(a->x1, a->y1, a->x2, a->y2, px);
    if (!lit && lv_disp_flush_is_last(drv)) { /* đèn nền chỉ bật khi khung đầu đã vẽ xong */
        lit = true;
        cyd_lcd_backlight(true);
    }
    lv_disp_flush_ready(drv);
}

static void tick_cb(void *arg) { lv_tick_inc(5); }

static volatile uint32_t s_frame_max_us, s_frame_sum_us, s_frame_n;

/* Thời gian lv_timer_handler (vẽ + xử lý) từ lần đọc trước: max / trung bình (us), số lần. Đọc xong thì xoá. */
void cyd_ui_frame_stats(uint32_t *max_us, uint32_t *avg_us, uint32_t *n)
{
    uint32_t m = s_frame_max_us, c = s_frame_n, sum = s_frame_sum_us;
    s_frame_max_us = s_frame_sum_us = s_frame_n = 0;
    if (max_us) *max_us = m;
    if (avg_us) *avg_us = c ? sum / c : 0;
    if (n) *n = c;
}

static void lvgl_task(void *arg)
{
    int64_t last_flush = 0;
    for (;;) {
        cyd_lock(-1);
        int64_t f0 = esp_timer_get_time();
        uint32_t wait = lv_timer_handler();
        uint32_t fu = (uint32_t)(esp_timer_get_time() - f0);
        if (fu > s_frame_max_us) s_frame_max_us = fu;
        s_frame_sum_us += fu;
        s_frame_n++;
#if CONFIG_CYD_UI_MEMLOG
        static int64_t last_mem;
        if (esp_timer_get_time() - last_mem > 5000000) {
            lv_mem_monitor_t m;
            lv_mem_monitor(&m);
            ESP_LOGI("cyd_ui", "lv_mem: total %u free %u max_used %u", (unsigned)m.total_size, (unsigned)m.free_size, (unsigned)m.max_used);
            last_mem = esp_timer_get_time();
        }
#endif
        cyd_unlock();
        int64_t now = esp_timer_get_time();
        if (now - last_flush > 2000000) { /* ghi log ra thẻ mỗi 2 s */
            cyd_log_flush();
            last_flush = now;
        }
        if (wait > 30) wait = 30;
        if (wait < 5) wait = 5;
        vTaskDelay(pdMS_TO_TICKS(wait));
    }
}

esp_err_t cyd_ui_init(void)
{
    cyd_lcd_init(cyd_cfg_int("lcd_madctl", 0x68), cyd_cfg_int("lcd_invert", 0));

    s_lv_mutex = xSemaphoreCreateRecursiveMutex();
    lv_init();
    static lv_disp_draw_buf_t draw;
    lv_color_t *b1 = heap_caps_malloc(CYD_HRES * DRAW_LINES * sizeof(lv_color_t), MALLOC_CAP_DMA);
    lv_color_t *b2 = heap_caps_malloc(CYD_HRES * DRAW_LINES * sizeof(lv_color_t), MALLOC_CAP_DMA);
    if (!b1 || !b2) return ESP_ERR_NO_MEM;
    lv_disp_draw_buf_init(&draw, b1, b2, CYD_HRES * DRAW_LINES);

    static lv_disp_drv_t disp;
    lv_disp_drv_init(&disp);
    disp.hor_res = CYD_HRES;
    disp.ver_res = CYD_VRES;
    disp.flush_cb = flush_cb;
    disp.draw_buf = &draw;
    lv_disp_t *d = lv_disp_drv_register(&disp);
    lv_theme_t *th = lv_theme_default_init(d, lv_palette_main(LV_PALETTE_BLUE), lv_palette_main(LV_PALETTE_TEAL),
                                           true, LV_FONT_DEFAULT);
    lv_disp_set_theme(d, th);
    /* màn mặc định được tạo trước theme (nền trắng) -> chớp trắng lúc khởi động; tô đen ngay */
    lv_obj_set_style_bg_color(lv_scr_act(), lv_color_black(), 0);
    lv_obj_set_style_bg_opa(lv_scr_act(), LV_OPA_COVER, 0);

    cyd_touch_init();
    static lv_indev_drv_t indev;
    lv_indev_drv_init(&indev);
    indev.type = LV_INDEV_TYPE_POINTER;
    indev.read_cb = cyd_touch_read;
    lv_indev_drv_register(&indev);

    const esp_timer_create_args_t ta = {.callback = tick_cb, .name = "lvtick"};
    esp_timer_handle_t tick;
    esp_timer_create(&ta, &tick);
    esp_timer_start_periodic(tick, 5000);
    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 6144, NULL, 5, NULL, 1);
    /* Chưa hiệu chỉnh, hoặc giữ tay trên màn lúc khởi động -> màn hiệu chỉnh */
    if (!cyd_touch_calibrated() || cyd_touch_held(300)) cyd_touch_calibrate();
    return ESP_OK;
}

esp_err_t cyd_init(const char *tool_name)
{
    cyd_lcd_begin(); /* màn tự reset (120 ms) trong lúc mount SD */
    esp_err_t err = cyd_sys_init(tool_name);
    if (err == ESP_OK) err = cyd_ui_init();
    ESP_LOGI(TAG, "init xong (SD=%d, log=%s)", cyd_sd_mounted(), cyd_log_path());
    return err;
}
