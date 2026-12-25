#include "cat.h"
#include <string.h>

/* o viền, b lông, s vằn, w trắng, p hồng */
static const char *const BODY[] = {
    "...oo..........oo",
    "..obbo........obbo",
    "..obpbo......obpbo",
    "..obppboooooobppbo",
    "..obbbbbsbbsbbbbbo",
    "..obbbbbsbbsbbbbbo",
    ".obbbbbbbbbbbbbbbbo",
    ".obbbbbbbbbbbbbbbbo",
    ".obbbbbbbbbbbbbbbbo",
    ".obbbbbbwppwbbbbbbo",
    ".obbbbbwwwwwwbbbbbo",
    "..obbbbbwwwwbbbbbo",
    "...oobbbbbbbbbboo",
    "....obbbbbbbbbbo",
    "...obbbbwwwwbbbbo",
    "...obbbwwwwwwbbbo",
    "..obbbbwwwwwwbbbbo",
    "..obbbbwwwwwwbbbbo",
    "..obbbbbwwwwbbbbbo",
    "..obwwobbbbbbowwbo",
    "...oooooooooooooo",
};
#define ROWS (sizeof BODY / sizeof BODY[0])

static cat_mood_t s_mood;
static uint8_t s_f;     /* số khung */
static uint8_t s_shown; /* dáng đang hiện */

/* Dáng = tổ hợp bit, để biết hình có đổi không */
enum { P_TAIL = 1, P_SHUT = 2, P_HAPPY = 4, P_MOUTH = 8, P_UP = 16, P_PAW_L = 32, P_PAW_R = 64 };

static uint8_t pose(void)
{
    uint8_t f = s_f;
    switch (s_mood) {
    case CAT_ALARM: return P_HAPPY | P_MOUTH | (f & 1 ? P_UP | P_TAIL | P_PAW_L : P_PAW_R);
    case CAT_SLEEP: return P_SHUT | (f / 6 % 2 ? P_TAIL : 0);
    case CAT_WORK: return (f % 16 == 0 ? P_SHUT : 0) | (f / 2 % 2 ? P_TAIL : 0);
    default: return (f % 14 == 0 ? P_SHUT : 0) | (f / 4 % 2 ? P_TAIL : 0);
    }
}

static lv_color_t color(char c)
{
    switch (c) {
    case 'o': return lv_color_hex(0x5a3420);
    case 'b': return lv_color_hex(0xf6a04d);
    case 's': return lv_color_hex(0xd07a2c);
    case 'w': return lv_color_hex(0xfff3e0);
    case 'p': return lv_color_hex(0xff8fa3);
    case 'r': return lv_color_hex(0xc0344c);
    case 'k': return lv_color_hex(0x22160f);
    default: return lv_color_white();
    }
}

static lv_draw_ctx_t *s_ctx;
static lv_draw_rect_dsc_t s_d;
static lv_coord_t s_x, s_y;

static void box(int x, int y, int w, int h, char c)
{
    lv_area_t a = {s_x + x * CAT_PX, s_y + y * CAT_PX, s_x + (x + w) * CAT_PX - 1, s_y + (y + h) * CAT_PX - 1};
    s_d.bg_color = color(c);
    lv_draw_rect(s_ctx, &s_d, &a);
}

static void eye(int x, uint8_t p) /* x: cột giữa trái của mắt rộng 2 */
{
    if (p & P_HAPPY) {
        box(x - 1, 8, 1, 1, 'k');
        box(x, 7, 2, 1, 'k');
        box(x + 2, 8, 1, 1, 'k');
    } else if (p & P_SHUT) {
        box(x - 1, 8, 4, 1, 'k');
    } else {
        box(x, 6, 2, 3, 'k');
        box(x, 6, 1, 1, 'W');
    }
}

static void draw_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    uint8_t p = s_shown;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    s_ctx = lv_event_get_draw_ctx(e);
    s_x = a.x1 + CAT_PX;
    s_y = a.y1 + (p & P_UP ? 0 : 2 * CAT_PX);
    lv_draw_rect_dsc_init(&s_d);

    /* đuôi vẽ trước, nằm sau thân */
    box(17, 18, 3, 2, 'o');
    if (p & P_TAIL) {
        box(20, 16, 2, 3, 'o');
        box(21, 13, 2, 3, 'o');
        box(21, 12, 2, 1, 'w');
    } else {
        box(20, 15, 2, 4, 'o');
        box(19, 12, 2, 3, 'o');
        box(19, 11, 2, 1, 'w');
    }
    for (size_t y = 0; y < ROWS; y++) { /* gộp các ô cùng màu liền nhau */
        const char *r = BODY[y];
        for (int x = 0, n; r[x]; x += n) {
            for (n = 1; r[x + n] == r[x]; n++) {}
            if (r[x] != '.') box(x, y, n, 1, r[x]);
        }
    }
    eye(5, p);
    eye(13, p);
    box(-1, 9, 3, 1, 'o'); /* ria */
    box(18, 9, 3, 1, 'o');
    if (p & P_MOUTH) box(9, 11, 2, 2, 'r');
    else box(9, 11, 2, 1, 's');
    if (p & P_PAW_L) {
        box(1, 11, 3, 4, 'o');
        box(2, 12, 1, 3, 'b');
        box(2, 11, 1, 1, 'w');
    }
    if (p & P_PAW_R) {
        box(16, 11, 3, 4, 'o');
        box(17, 12, 1, 3, 'b');
        box(17, 11, 1, 1, 'w');
    }
}

lv_obj_t *cat_create(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, CAT_W, CAT_H);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(o, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    return o;
}

void cat_set_mood(lv_obj_t *cat, cat_mood_t m)
{
    if (m == s_mood) return;
    s_mood = m;
    s_f = 1;
    s_shown = pose();
    lv_obj_invalidate(cat);
}

void cat_step(lv_obj_t *cat)
{
    s_f++;
    uint8_t p = pose();
    if (p == s_shown) return;
    s_shown = p;
    lv_obj_invalidate(cat);
}
