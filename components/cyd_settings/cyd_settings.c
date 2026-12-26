#include "cyd_settings.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nvs.h"

bool cyd_set_get(const char *ns, const char *key, char *out, size_t n)
{
    nvs_handle_t h;
    size_t len = 0;
    bool ok = false;
    if (!out || !n) return false;
    out[0] = 0;
    if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) return false;
    if (nvs_get_str(h, key, NULL, &len) == ESP_OK && len) {
        if (len <= n) {
            size_t l = n;
            ok = nvs_get_str(h, key, out, &l) == ESP_OK;
        } else {
            char *t = malloc(len);
            if (t && nvs_get_str(h, key, t, &len) == ESP_OK) {
                memcpy(out, t, n - 1);
                out[n - 1] = 0;
                ok = true;
            }
            free(t);
        }
    }
    nvs_close(h);
    if (!ok) out[0] = 0;
    return ok;
}

bool cyd_set_has(const char *ns, const char *key)
{
    nvs_handle_t h;
    size_t len = 0;
    bool ok = false;
    if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) return false;
    ok = nvs_get_str(h, key, NULL, &len) == ESP_OK && len > 1;
    nvs_close(h);
    return ok;
}

esp_err_t cyd_set_put(const char *ns, const char *key, const char *val)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(ns, NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    if (val && *val) e = nvs_set_str(h, key, val);
    else { e = nvs_erase_key(h, key); if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK; }
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}

int32_t cyd_set_get_i(const char *ns, const char *key, int32_t def)
{
    nvs_handle_t h;
    int32_t v = def;
    if (nvs_open(ns, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_i32(h, key, &v) != ESP_OK) v = def;
        nvs_close(h);
    }
    return v;
}

esp_err_t cyd_set_put_i(const char *ns, const char *key, int32_t val)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(ns, NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    e = nvs_set_i32(h, key, val);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}

bool cyd_set_get_blob(const char *ns, const char *key, void *out, size_t len)
{
    nvs_handle_t h;
    size_t l = len;
    bool ok = false;
    if (nvs_open(ns, NVS_READONLY, &h) == ESP_OK) {
        ok = nvs_get_blob(h, key, out, &l) == ESP_OK && l == len;
        nvs_close(h);
    }
    return ok;
}

esp_err_t cyd_set_put_blob(const char *ns, const char *key, const void *data, size_t len)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(ns, NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    e = nvs_set_blob(h, key, data, len);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}

static bool secret(const char *k)
{
    return !strcmp(k, "key") || !strcmp(k, "pass") || !strcmp(k, "password") || !strcmp(k, "token");
}

bool cyd_set_cmd(const char *ns, const char *line)
{
    char cmd[8], key[24];
    int used = 0;
    if (sscanf(line, "%7s %23s%n", cmd, key, &used) < 2) return false;
    const char *val = line + used;
    while (*val == ' ') val++;
    if (!strcmp(cmd, "set") && *val) {
        printf("CFG set %s %s\n", key, cyd_set_put(ns, key, val) == ESP_OK ? "OK" : "ERR");
    } else if (!strcmp(cmd, "del")) {
        printf("CFG del %s %s\n", key, cyd_set_put(ns, key, NULL) == ESP_OK ? "OK" : "ERR");
    } else if (!strcmp(cmd, "has")) {
        printf("CFG has %s %d\n", key, cyd_set_has(ns, key));
    } else if (!strcmp(cmd, "get")) {
        char b[130];
        bool f = cyd_set_get(ns, key, b, sizeof(b));
        if (!f) printf("CFG get %s (none)\n", key);
        else if (secret(key)) printf("CFG get %s (set, %d chars)\n", key, (int)strlen(b));
        else printf("CFG get %s %s\n", key, b);
    } else {
        return false;
    }
    return true;
}
