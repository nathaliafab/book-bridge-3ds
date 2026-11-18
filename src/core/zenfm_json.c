/* SPDX-License-Identifier: LicenseRef-TBD */
#include "zenfm_json.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "secret.h"
#include "url.h"

#define MAX_SAFE_INT 9007199254740992.0 /* 2^53, exactly representable in a double */

static cJSON *parse_object(const char *json, size_t len)
{
    if (!json || len == 0 || len > BB_JSON_MAX_BYTES) return NULL;
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root && !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static const char *get_str(const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return (cJSON_IsString(v) && v->valuestring) ? v->valuestring : NULL;
}

static bool get_int(const cJSON *obj, const char *key, int64_t *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsNumber(v)) return false;
    double d = v->valuedouble;
    if (!isfinite(d) || d < 0 || d > MAX_SAFE_INT) return false;
    *out = (int64_t)d;
    return true;
}

static bb_status copy_str(const char *src, char *dst, size_t dst_size)
{
    if (!src || !dst || dst_size == 0) return BB_ERR_INVALID_ARG;
    size_t n = strlen(src);
    if (n >= dst_size) return BB_ERR_TOO_BIG;
    memcpy(dst, src, n + 1);
    return BB_OK;
}

bb_status bb_json_parse_health(const char *json, size_t len, char *version, size_t version_size)
{
    cJSON *root = parse_object(json, len);
    if (!root) return BB_ERR_PARSE;
    const char *status = get_str(root, "status");
    const char *ver = get_str(root, "version");
    bb_status r = BB_OK;
    if (!status || strcmp(status, "ok") != 0) r = BB_ERR_PARSE;
    else if (version && version_size) r = copy_str(ver ? ver : "", version, version_size);
    cJSON_Delete(root);
    return r;
}

static bool parse_type(const char *s, bb_entry_type *t)
{
    if (strcmp(s, "file") == 0) { *t = BB_ENTRY_FILE; return true; }
    if (strcmp(s, "directory") == 0) { *t = BB_ENTRY_DIR; return true; }
    if (strcmp(s, "symlink") == 0 || strcmp(s, "special") == 0) { *t = BB_ENTRY_OTHER; return true; }
    return false;
}

bb_status bb_json_parse_listing(const char *json, size_t len, bb_entry_list *out)
{
    if (!out) return BB_ERR_INVALID_ARG;
    cJSON *root = parse_object(json, len);
    if (!root) return BB_ERR_PARSE;
    const cJSON *entries = cJSON_GetObjectItemCaseSensitive(root, "entries");
    if (!cJSON_IsArray(entries)) { cJSON_Delete(root); return BB_ERR_PARSE; }

    const cJSON *trunc = cJSON_GetObjectItemCaseSensitive(root, "truncated");
    if (cJSON_IsTrue(trunc)) out->truncated = true;

    bb_status r = BB_OK;
    const cJSON *it;
    cJSON_ArrayForEach(it, entries)
    {
        if (out->count >= BB_MAX_ENTRIES) { out->truncated = true; break; }
        const char *name = get_str(it, "name");
        const char *path = get_str(it, "path");
        const char *type = get_str(it, "type");
        const char *mtime = get_str(it, "modifiedAt");
        int64_t size = 0;
        bb_entry_type t;
        if (!cJSON_IsObject(it) || !name || !path || !type || !parse_type(type, &t) ||
            !get_int(it, "size", &size) || name[0] == '\0' || strlen(name) > BB_NAME_MAX_LEN ||
            !bb_path_is_valid(path)) {
            out->skipped++;
            continue;
        }
        const cJSON *hid = cJSON_GetObjectItemCaseSensitive(it, "hidden");
        r = bb_entry_list_push(out, name, path, t, size, mtime, cJSON_IsTrue(hid));
        if (r != BB_OK) break;
    }
    cJSON_Delete(root);
    return r;
}

bb_status bb_json_parse_usage(const char *json, size_t len, int64_t *used, int64_t *total)
{
    cJSON *root = parse_object(json, len);
    if (!root) return BB_ERR_PARSE;
    int64_t u, t;
    bb_status r = (get_int(root, "used", &u) && get_int(root, "total", &t)) ? BB_OK : BB_ERR_PARSE;
    if (r == BB_OK) { *used = u; *total = t; }
    cJSON_Delete(root);
    return r;
}

bb_status bb_json_parse_checksum_sha256(const char *json, size_t len, char hex[65])
{
    cJSON *root = parse_object(json, len);
    if (!root) return BB_ERR_PARSE;
    const char *alg = get_str(root, "algorithm");
    const char *val = get_str(root, "value");
    bb_status r = BB_ERR_PARSE;
    if (alg && val && strcmp(alg, "sha256") == 0 && strlen(val) == 64) {
        r = BB_OK;
        for (int i = 0; i < 64; i++) {
            char c = val[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) { r = BB_ERR_PARSE; break; }
        }
        if (r == BB_OK) memcpy(hex, val, 65);
    }
    cJSON_Delete(root);
    return r;
}

bb_status bb_json_parse_csrf(const char *json, size_t len, char *csrf, size_t csrf_size)
{
    cJSON *root = parse_object(json, len);
    if (!root) return BB_ERR_PARSE;
    const char *v = get_str(root, "csrfToken");
    bb_status r = BB_ERR_PARSE;
    if (v && bb_token_is_valid(v)) r = copy_str(v, csrf, csrf_size);
    if (v) bb_secure_zero((void *)v, strlen(v)); /* cJSON owns this heap string */
    cJSON_Delete(root);
    return r;
}

bb_status bb_json_parse_token(const char *json, size_t len, char *token, size_t token_size)
{
    cJSON *root = parse_object(json, len);
    if (!root) return BB_ERR_PARSE;
    const char *v = get_str(root, "token");
    bb_status r = BB_ERR_PARSE;
    if (v && bb_token_is_valid(v)) r = copy_str(v, token, token_size);
    if (v) bb_secure_zero((void *)v, strlen(v)); /* the new token must not linger in freed heap */
    cJSON_Delete(root);
    return r;
}

bb_status bb_json_escape(const char *in, char *out, size_t out_size)
{
    if (!in || !out || out_size == 0) return BB_ERR_INVALID_ARG;
    size_t o = 0;
    for (; *in; in++) {
        unsigned char c = (unsigned char)*in;
        char buf[8];
        size_t n;
        switch (c) {
        case '"':  memcpy(buf, "\\\"", 2); n = 2; break;
        case '\\': memcpy(buf, "\\\\", 2); n = 2; break;
        case '\n': memcpy(buf, "\\n", 2); n = 2; break;
        case '\r': memcpy(buf, "\\r", 2); n = 2; break;
        case '\t': memcpy(buf, "\\t", 2); n = 2; break;
        default:
            if (c < 0x20 || c == 0x7f) n = (size_t)snprintf(buf, sizeof buf, "\\u%04x", c);
            else { buf[0] = (char)c; n = 1; }
        }
        if (o + n + 1 > out_size) { out[0] = '\0'; return BB_ERR_TOO_BIG; }
        memcpy(out + o, buf, n);
        o += n;
    }
    out[o] = '\0';
    return BB_OK;
}

static bb_status build_object1(const char *key, const char *value, char *out, size_t out_size)
{
    char esc[2048];
    bb_status r = bb_json_escape(value, esc, sizeof esc);
    int n = (r == BB_OK) ? snprintf(out, out_size, "{\"%s\":\"%s\"}", key, esc) : -1;
    bb_secure_zero(esc, sizeof esc); /* on every path: it may hold part of the password */
    if (r != BB_OK) return r;
    return (n > 0 && (size_t)n < out_size) ? BB_OK : BB_ERR_TOO_BIG;
}

bb_status bb_json_build_login(const char *password, char *out, size_t out_size)
{
    if (!password || password[0] == '\0') return BB_ERR_INVALID_ARG;
    return build_object1("password", password, out, out_size);
}

bb_status bb_json_build_create_token(const char *name, long expires_in_seconds, char *out,
                                     size_t out_size)
{
    if (!name || name[0] == '\0' || expires_in_seconds < 60 || expires_in_seconds > 31536000)
        return BB_ERR_INVALID_ARG;
    char esc[256];
    bb_status r = bb_json_escape(name, esc, sizeof esc);
    if (r != BB_OK) return r;
    int n = snprintf(out, out_size, "{\"name\":\"%s\",\"expiresInSeconds\":%ld}", esc,
                     expires_in_seconds);
    return (n > 0 && (size_t)n < out_size) ? BB_OK : BB_ERR_TOO_BIG;
}
