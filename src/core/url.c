/* SPDX-License-Identifier: LicenseRef-TBD */
#include "url.h"

#include <stdio.h>
#include <string.h>

static bool is_unreserved(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~';
}

int bb_url_encode(const char *in, bool keep_slash, char *out, size_t out_size)
{
    static const char hex[] = "0123456789ABCDEF";
    if (!in || !out || out_size == 0) return -1;
    size_t o = 0;
    for (size_t i = 0; in[i] != '\0'; i++) {
        unsigned char c = (unsigned char)in[i];
        if (is_unreserved(c) || (keep_slash && c == '/')) {
            if (o + 1 >= out_size) { out[0] = '\0'; return -1; }
            out[o++] = (char)c;
        } else {
            if (o + 3 >= out_size) { out[0] = '\0'; return -1; }
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    out[o] = '\0';
    return (int)o;
}

bool bb_path_is_valid(const char *path)
{
    if (!path || path[0] != '/') return false;
    size_t len = strlen(path);
    if (len > BB_PATH_MAX_LEN) return false;
    size_t seg_start = 1;
    for (size_t i = 0; i <= len; i++) {
        unsigned char c = (unsigned char)path[i];
        if (i < len && (c < 0x20 || c == 0x7f)) return false;
        if (i == len || c == '/') {
            size_t seg_len = i - seg_start;
            if (seg_len == 1 && path[seg_start] == '.') return false;
            if (seg_len == 2 && path[seg_start] == '.' && path[seg_start + 1] == '.') return false;
            seg_start = i + 1;
        }
    }
    return true;
}

bb_status bb_path_join(const char *dir, const char *name, char *out, size_t out_size)
{
    if (!dir || !name || !out || out_size == 0) return BB_ERR_INVALID_ARG;
    if (!bb_path_is_valid(dir) || name[0] == '\0' || strchr(name, '/') != NULL ||
        strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return BB_ERR_INVALID_ARG;
    size_t dlen = strlen(dir);
    while (dlen > 0 && dir[dlen - 1] == '/') dlen--;
    int n = snprintf(out, out_size, "%.*s/%s", (int)dlen, dir, name);
    if (n < 0 || (size_t)n >= out_size) return BB_ERR_TOO_BIG;
    return bb_path_is_valid(out) ? BB_OK : BB_ERR_INVALID_ARG; /* control chars, length */
}

bb_status bb_url_build(const char *base, const char *endpoint, const char *path,
                       const char *extra_query, char *out, size_t out_size)
{
    if (!base || !endpoint || !out || out_size == 0) return BB_ERR_INVALID_ARG;
    if (endpoint[0] != '/') return BB_ERR_INVALID_ARG;
    if (path && !bb_path_is_valid(path)) return BB_ERR_INVALID_ARG;

    size_t base_len = strlen(base);
    while (base_len > 0 && base[base_len - 1] == '/') base_len--;

    int n = snprintf(out, out_size, "%.*s%s", (int)base_len, base, endpoint);
    if (n < 0 || (size_t)n >= out_size) return BB_ERR_TOO_BIG;
    size_t used = (size_t)n;

    const char *sep = "?";
    if (path) {
        if (used + 6 >= out_size) return BB_ERR_TOO_BIG;
        memcpy(out + used, "?path=", 7);
        used += 6;
        int e = bb_url_encode(path, true, out + used, out_size - used);
        if (e < 0) return BB_ERR_TOO_BIG;
        used += (size_t)e;
        sep = "&";
    }
    if (extra_query && extra_query[0] != '\0') {
        n = snprintf(out + used, out_size - used, "%s%s", sep, extra_query);
        if (n < 0 || (size_t)n >= out_size - used) return BB_ERR_TOO_BIG;
    }
    return BB_OK;
}
