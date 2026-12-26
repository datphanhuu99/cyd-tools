/* Phần web riêng của tool gemini, gắn vào trang cài đặt chung của cyd_net. */
#include <stdio.h>
#include <string.h>
#include "app.h"
#include "cyd_settings.h"

static const cyd_web_field_t FIELDS[] = {
    { "key", "Gemini API key", "AIza... (empty = keep, - = clear)", true },
    { "model", "Model", "auto (- = auto)", false },
};

static esp_err_t status(cyd_web_emit_t em, void *cx)
{
    char m[96], b[400];
    cyd_set_get(NS, "model", m, sizeof(m));
    snprintf(b, sizeof(b), "Status: <b>%s</b><br>API key: %s<br>Model: %s<br><br>Answer:\n", gemini_status(),
             cyd_set_has(NS, "key") ? "set" : "<b>missing</b>", *m ? m : "(auto)");
    if (em(cx, b) != ESP_OK) return ESP_FAIL;
    char part[200];
    for (size_t off = 0, n; (n = gemini_answer_part(off, part, sizeof(part))) > 0; off += n)
        if (cyd_web_escaped(em, cx, part) != ESP_OK) return ESP_FAIL;
    return ESP_OK;
}

static esp_err_t forms(cyd_web_emit_t em, void *cx)
{
    return em(cx, "<h2>Ask Gemini</h2><form method=post action=/ask><textarea name=q rows=3></textarea><button>Ask</button></form>");
}

static bool on_field(const char *key, char *val, size_t cap)
{
    if (!strcmp(key, "key")) cyd_set_put(NS, "model", "");   /* key mới -> tìm lại model */
    if (!strcmp(key, "model") && !strcmp(val, "auto")) val[0] = 0;
    return true;
}

static esp_err_t ask_post(httpd_req_t *r)
{
    static char q[400];
    if (cyd_web_read_body(r) < 0) return ESP_FAIL;
    if (cyd_web_field("q", q, sizeof(q)) && *q) gemini_ask(q);
    return cyd_web_redirect(r, "/");
}

cyd_net_cfg_t gemini_web_cfg(void)
{
    static const httpd_uri_t ask = { .uri = "/ask", .method = HTTP_POST, .handler = ask_post };
    cyd_net_web_add(&ask);
    return (cyd_net_cfg_t){
        .ns = NS, .hostname = "cyd-gemini", .ap_ssid = "CYD-Gemini", .title = "CYD Gemini", .need_key = "key",
        .fields = FIELDS, .nfields = sizeof(FIELDS) / sizeof(FIELDS[0]),
        .status = status, .forms = forms, .on_field = on_field,
    };
}
