/* cat: con mèo pixel vẽ thẳng bằng lv_draw_rect (không tốn RAM cho ảnh). */
#pragma once
#include "lvgl.h"
typedef enum { CAT_IDLE, CAT_WORK, CAT_SLEEP, CAT_ALARM } cat_mood_t;
#define CAT_PX 6
#define CAT_W (25 * CAT_PX)
#define CAT_H (23 * CAT_PX)
lv_obj_t *cat_create(lv_obj_t *parent);
void cat_set_mood(lv_obj_t *cat, cat_mood_t m);
void cat_step(lv_obj_t *cat); /* khung hình kế tiếp; chỉ vẽ lại khi hình đổi */
