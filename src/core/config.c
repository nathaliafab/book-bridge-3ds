/* SPDX-License-Identifier: LicenseRef-TBD */
#include "config.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "net_policy.h"
#include "url.h"

void bb_config_defaults(bb_config *c)
{
    memset(c, 0, sizeof *c);
    strcpy(c->books_dir, BB_DEFAULT_BOOKS_DIR);
    strcpy(c->reader_dir, BB_DEFAULT_READER_DIR);
}

bool bb_local_dir_is_valid(const char *dir)
{
    if (!dir || strncmp(dir, "sdmc:/", 6) != 0) return false;
    size_t len = strlen(dir);
    if (len >= BB_DIR_MAX || len < 7) return false;
    /* reuse the remote-path rules on the part after "sdmc:" */
    return bb_path_is_valid(dir + 5);
}

bool bb_pin_is_valid(const char *pin)
{
    if (!pin) return false;
    size_t n = strlen(pin);
    if (n == 0) return true;
    if (n != 44 || pin[43] != '=') return false;
    for (size_t i = 0; i < 43; i++) {
        char c = pin[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/';
        if (!ok) return false;
    }
    return true;
}

bb_status bb_config_validate(const bb_config *c, bool allow_loopback)
{
    if (!c) return BB_ERR_INVALID_ARG;
    if (bb_net_check_base_url(c->base_url, allow_loopback) != BB_NET_OK) return BB_ERR_POLICY;
    if (!bb_token_is_valid(c->token)) return BB_ERR_INVALID_ARG;
    if (!bb_pin_is_valid(c->pin)) return BB_ERR_INVALID_ARG;
    if (!bb_local_dir_is_valid(c->books_dir)) return BB_ERR_INVALID_ARG;
    if (!bb_path_is_valid(c->reader_dir)) return BB_ERR_INVALID_ARG;
    return BB_OK;
}

void bb_config_label(const char *base_url, char out[BB_NAME_LEN])
{
    const char *h = strstr(base_url, "://");
    h = h ? h + 3 : base_url;
    size_t n = strcspn(h, ":/");
    snprintf(out, BB_NAME_LEN, "KOReader at %.*s", (int)(n > 19 ? 19 : n), h);
}

/* Older versions used another key for the remote folder: accept any other "*_dir". */
static const char *remote_dir_key(const cJSON *root)
{
    const cJSON *it;
    if (cJSON_GetObjectItemCaseSensitive(root, "reader_dir")) return "reader_dir";
    cJSON_ArrayForEach(it, root)
    {
        size_t n = strlen(it->string);
        if (n > 4 && strcmp(it->string + n - 4, "_dir") == 0 && strcmp(it->string, "books_dir") != 0) return it->string;
    }
    return NULL;
}

static bool saved_is_valid(const char *url, const char *token, const char *pin, bool allow_loopback)
{
    return bb_net_check_base_url(url, allow_loopback) == BB_NET_OK && bb_token_is_valid(token) && bb_pin_is_valid(pin);
}

void bb_config_stash_active(bb_config *c)
{
    if (!saved_is_valid(c->base_url, c->token, c->pin, false)) { /* nothing worth keeping */
        c->name[0] = c->base_url[0] = c->token[0] = c->pin[0] = '\0';
        return;
    }
    bb_saved keep[BB_MAX_RECENT];
    int n = 0;
    for (int i = 0; i < c->n_recent && n < BB_MAX_RECENT - 1; i++)
        if (strcmp(c->recent[i].base_url, c->base_url) != 0) keep[n++] = c->recent[i];
    memmove(&c->recent[1], keep, (size_t)n * sizeof keep[0]);
    snprintf(c->recent[0].name, sizeof c->recent[0].name, "%s", c->name);
    snprintf(c->recent[0].base_url, sizeof c->recent[0].base_url, "%s", c->base_url);
    snprintf(c->recent[0].token, sizeof c->recent[0].token, "%s", c->token);
    snprintf(c->recent[0].pin, sizeof c->recent[0].pin, "%s", c->pin);
    c->n_recent = n + 1;
    bb_secure_zero(keep, sizeof keep);
    c->name[0] = c->base_url[0] = c->token[0] = c->pin[0] = '\0';
}

bb_status bb_config_use_recent(bb_config *c, int i)
{
    if (!c || i < 0 || i >= c->n_recent) return BB_ERR_INVALID_ARG;
    bb_saved tmp;
    snprintf(tmp.name, sizeof tmp.name, "%s", c->name);
    snprintf(tmp.base_url, sizeof tmp.base_url, "%s", c->base_url);
    snprintf(tmp.token, sizeof tmp.token, "%s", c->token);
    snprintf(tmp.pin, sizeof tmp.pin, "%s", c->pin);
    /* same field sizes on both sides, and every string is already NUL-terminated */
    memcpy(c->name, c->recent[i].name, sizeof c->name);
    memcpy(c->base_url, c->recent[i].base_url, sizeof c->base_url);
    memcpy(c->token, c->recent[i].token, sizeof c->token);
    memcpy(c->pin, c->recent[i].pin, sizeof c->pin);
    if (tmp.base_url[0] != '\0') {
        c->recent[i] = tmp;
    } else { /* nothing to swap in: just drop the entry */
        memmove(&c->recent[i], &c->recent[i + 1], (size_t)(c->n_recent - i - 1) * sizeof c->recent[0]);
        c->n_recent--;
        bb_secure_zero(&c->recent[c->n_recent], sizeof c->recent[0]); /* the old copy of the token */
    }
    bb_secure_zero(&tmp, sizeof tmp);
    return BB_OK;
}

static bool copy_field(const cJSON *obj, const char *key, char *dst, size_t dst_size)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsString(v) || !v->valuestring) return false;
    size_t n = strlen(v->valuestring);
    if (n >= dst_size) return false;
    memcpy(dst, v->valuestring, n + 1);
    return true;
}

bb_status bb_config_parse(const char *json, size_t len, bool allow_loopback, bb_config *out)
{
    if (!json || !out || len == 0 || len > BB_CONFIG_MAX_BYTES) return BB_ERR_INVALID_ARG;
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root || !cJSON_IsObject(root)) { cJSON_Delete(root); return BB_ERR_PARSE; }

    bb_config c;
    bb_config_defaults(&c);
    const cJSON *ver = cJSON_GetObjectItemCaseSensitive(root, "version");
    bool ok = cJSON_IsNumber(ver) && ver->valueint == BB_CONFIG_VERSION;
    ok = ok && copy_field(root, "base_url", c.base_url, sizeof c.base_url);
    ok = ok && copy_field(root, "token", c.token, sizeof c.token);
    if (ok && cJSON_GetObjectItemCaseSensitive(root, "pin")) ok = copy_field(root, "pin", c.pin, sizeof c.pin);
    /* optional folders keep their defaults when absent, but must be valid when present */
    if (ok && cJSON_GetObjectItemCaseSensitive(root, "books_dir"))
        ok = copy_field(root, "books_dir", c.books_dir, sizeof c.books_dir);
    const char *dir_key = ok ? remote_dir_key(root) : NULL;
    if (dir_key) ok = copy_field(root, dir_key, c.reader_dir, sizeof c.reader_dir);
    if (ok) bb_config_label(c.base_url, c.name); /* not read back: older versions saved another wording */
    bb_status r = BB_OK;
    const cJSON *rec = cJSON_GetObjectItemCaseSensitive(root, "recent");
    if (ok && rec) {
        ok = cJSON_IsArray(rec) && cJSON_GetArraySize(rec) <= BB_MAX_RECENT;
        const cJSON *it;
        cJSON_ArrayForEach(it, rec)
        {
            if (!ok) break;
            bb_saved *sv = &c.recent[c.n_recent];
            ok = cJSON_IsObject(it) && copy_field(it, "base_url", sv->base_url, sizeof sv->base_url) &&
                 copy_field(it, "token", sv->token, sizeof sv->token);
            if (ok && cJSON_GetObjectItemCaseSensitive(it, "pin")) ok = copy_field(it, "pin", sv->pin, sizeof sv->pin);
            if (!ok) break;
            if (!saved_is_valid(sv->base_url, sv->token, sv->pin, allow_loopback)) { /* drop it: one bad entry must not lock the user out */
                bb_secure_zero(sv, sizeof *sv);
                continue;
            }
            bb_config_label(sv->base_url, sv->name);
            c.n_recent++;
        }
    }
    cJSON_Delete(root);

    if (r == BB_OK) r = ok ? bb_config_validate(&c, allow_loopback) : BB_ERR_PARSE;
    if (r == BB_OK) *out = c;
    bb_secure_zero(&c, sizeof c);
    return r;
}

bb_status bb_config_serialize(const bb_config *c, char *out, size_t out_size)
{
    if (!c || !out || out_size == 0) return BB_ERR_INVALID_ARG;
    cJSON *root = cJSON_CreateObject();
    if (!root) return BB_ERR_NOMEM;
    cJSON_AddNumberToObject(root, "version", BB_CONFIG_VERSION);
    cJSON_AddStringToObject(root, "base_url", c->base_url);
    cJSON_AddStringToObject(root, "token", c->token);
    if (c->pin[0]) cJSON_AddStringToObject(root, "pin", c->pin);
    cJSON_AddStringToObject(root, "books_dir", c->books_dir);
    cJSON_AddStringToObject(root, "reader_dir", c->reader_dir);
    cJSON *rec = c->n_recent > 0 ? cJSON_AddArrayToObject(root, "recent") : NULL;
    for (int i = 0; rec && i < c->n_recent; i++) {
        cJSON *o = cJSON_CreateObject();
        if (!o) break;
        cJSON_AddStringToObject(o, "base_url", c->recent[i].base_url);
        cJSON_AddStringToObject(o, "token", c->recent[i].token);
        if (c->recent[i].pin[0]) cJSON_AddStringToObject(o, "pin", c->recent[i].pin);
        cJSON_AddItemToArray(rec, o);
    }
    bool ok = cJSON_PrintPreallocated(root, out, (int)out_size, 1);
    cJSON_Delete(root);
    return ok ? BB_OK : BB_ERR_TOO_BIG;
}
