/* SPDX-License-Identifier: LicenseRef-TBD */
#include "release.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"

static bool number(const char **p, int max, int *out)
{
    int v = 0, digits = 0;
    for (; **p >= '0' && **p <= '9'; (*p)++, digits++) {
        v = v * 10 + (**p - '0');
        if (v > max) return false;
    }
    *out = v;
    return digits > 0;
}

bool bb_version_parse(const char *text, bb_version *out)
{
    if (!text || !out) return false;
    const char *p = text;
    bb_version v;
    if (*p == 'v') p++;
    if (!number(&p, BB_VERSION_MAJOR_MAX, &v.major) || *p++ != '.') return false;
    if (!number(&p, BB_VERSION_MINOR_MAX, &v.minor) || *p++ != '.') return false;
    if (!number(&p, BB_VERSION_MICRO_MAX, &v.micro) || *p != '\0') return false;
    *out = v;
    return true;
}

int bb_version_cmp(bb_version a, bb_version b)
{
    if (a.major != b.major) return a.major - b.major;
    if (a.minor != b.minor) return a.minor - b.minor;
    return a.micro - b.micro;
}

static const char *get_str(const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static bool parse_digest(const char *s, char out[BB_SHA256_HEX_LEN])
{
    if (!s || strncmp(s, "sha256:", 7) != 0) return false;
    s += 7;
    if (strlen(s) != BB_SHA256_HEX_LEN - 1 || strspn(s, "0123456789abcdef") != BB_SHA256_HEX_LEN - 1) return false;
    memcpy(out, s, BB_SHA256_HEX_LEN);
    return true;
}

static bool parse_release(const cJSON *root, bb_release *r)
{
    const char *tag = get_str(root, "tag_name");
    if (!bb_version_parse(tag, &r->version)) return false;
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(root, "assets"))
    {
        const char *name = get_str(it, "name");
        if (!name || strcmp(name, BB_RELEASE_ASSET) != 0) continue;
        const cJSON *size = cJSON_GetObjectItemCaseSensitive(it, "size");
        if (!cJSON_IsNumber(size)) return false;
        double d = size->valuedouble;
        if (!(d >= 1 && d <= BB_RELEASE_CIA_MAX) || floor(d) != d) return false;
        r->size = (uint32_t)d;
        if (!parse_digest(get_str(it, "digest"), r->sha256)) return false;
        int n = snprintf(r->url, sizeof r->url, "https://github.com/%s/releases/download/%s/%s", BB_RELEASE_REPO,
                         tag, BB_RELEASE_ASSET);
        return n > 0 && (size_t)n < sizeof r->url;
    }
    return false;
}

bb_status bb_release_parse(const char *json, size_t len, bb_release *out)
{
    if (!json || !out) return BB_ERR_INVALID_ARG;
    if (len == 0 || len > BB_RELEASE_JSON_MAX) return BB_ERR_PARSE;
    cJSON *root = cJSON_ParseWithLength(json, len);
    memset(out, 0, sizeof *out);
    bool ok = cJSON_IsObject(root) && parse_release(root, out);
    cJSON_Delete(root);
    return ok ? BB_OK : BB_ERR_PARSE;
}
