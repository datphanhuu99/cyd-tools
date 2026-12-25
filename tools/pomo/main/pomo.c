#include "pomo.h"

static int64_t len_ms(const pomo_cfg_t *c, phase_t ph)
{
    int m = ph == PH_WORK ? c->work : ph == PH_SHORT ? c->brk : c->lbrk;
    return (m > 0 ? m : 1) * 60000LL;
}

int64_t pomo_length(const pomo_t *p) { return len_ms(&p->cfg, p->phase); }

void pomo_init(pomo_t *p, const pomo_cfg_t *c)
{
    *p = (pomo_t){.cfg = *c};
    p->left = pomo_length(p);
}

void pomo_set_cfg(pomo_t *p, const pomo_cfg_t *c)
{
    p->cfg = *c;
    if (p->state == ST_IDLE) p->left = pomo_length(p);
}

phase_t pomo_next(const pomo_t *p)
{
    if (p->phase != PH_WORK) return PH_WORK;
    /* done đã tính lần vừa xong khi đang báo */
    int d = p->done + (p->state == ST_ALARM ? 0 : 1);
    return d >= p->cfg.rounds ? PH_LONG : PH_SHORT;
}

static void enter(pomo_t *p, phase_t ph, bool run, int64_t now)
{
    if (p->phase == PH_LONG) p->done = 0;
    p->phase = ph;
    p->left = pomo_length(p);
    p->state = run ? ST_RUN : ST_IDLE;
    p->deadline = now + p->left;
}

void pomo_toggle(pomo_t *p, int64_t now)
{
    switch (p->state) {
    case ST_IDLE:
    case ST_PAUSE:
        p->deadline = now + p->left;
        p->state = ST_RUN;
        break;
    case ST_RUN:
        p->left = pomo_left(p, now);
        p->state = ST_PAUSE;
        break;
    case ST_ALARM: enter(p, pomo_next(p), true, now); break;
    }
}

void pomo_skip(pomo_t *p, int64_t now)
{
    if (p->state == ST_ALARM) {
        pomo_toggle(p, now);
        return;
    }
    /* bỏ dở phiên làm việc: nghỉ ngắn, không tính vào vòng */
    enter(p, p->phase == PH_WORK ? PH_SHORT : PH_WORK, p->state == ST_RUN, now);
}

void pomo_reset(pomo_t *p)
{
    uint16_t t = p->total;
    pomo_cfg_t c = p->cfg;
    pomo_init(p, &c);
    p->total = t;
}

bool pomo_tick(pomo_t *p, int64_t now)
{
    if (p->state == ST_RUN && now >= p->deadline) {
        p->state = ST_ALARM;
        p->left = 0;
        p->deadline = now + POMO_ALARM_MS;
        if (p->phase == PH_WORK) {
            p->done++;
            p->total++;
        }
        return true;
    }
    if (p->state == ST_ALARM && now >= p->deadline) enter(p, pomo_next(p), p->cfg.autostart, now);
    return false;
}

int64_t pomo_left(const pomo_t *p, int64_t now)
{
    if (p->state != ST_RUN) return p->left;
    return p->deadline > now ? p->deadline - now : 0;
}
