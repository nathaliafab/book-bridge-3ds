/* SPDX-License-Identifier: LicenseRef-TBD */
#include "filename.h"

#include <stdio.h>
#include <string.h>

/* Returns the length (1-4) of a valid UTF-8 sequence at s, or 0 if invalid. */
static size_t utf8_seq_len(const unsigned char *s, size_t avail)
{
    unsigned char c = s[0];
    if (c < 0x80) return 1;
    size_t n;
    if (c >= 0xC2 && c <= 0xDF) n = 2;
    else if (c >= 0xE0 && c <= 0xEF) n = 3;
    else if (c >= 0xF0 && c <= 0xF4) n = 4;
    else return 0;
    if (avail < n) return 0;
    for (size_t i = 1; i < n; i++)
        if ((s[i] & 0xC0) != 0x80) return 0;
    if (c == 0xE0 && s[1] < 0xA0) return 0;  /* overlong */
    if (c == 0xED && s[1] > 0x9F) return 0;  /* surrogates */
    if (c == 0xF0 && s[1] < 0x90) return 0;  /* overlong */
    if (c == 0xF4 && s[1] > 0x8F) return 0;  /* > U+10FFFF */
    return n;
}

static bool is_bad_char(unsigned char c)
{
    return c < 0x20 || c == 0x7f || strchr("<>:\"/\\|?*", c) != NULL;
}

static bool is_reserved_stem(const char *s, size_t len)
{
    static const char *const names[] = {"CON", "PRN", "AUX", "NUL"};
    char up[8];
    if (len == 0 || len > 4) return false;
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        up[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    up[len] = '\0';
    for (size_t i = 0; i < 4; i++)
        if (strcmp(up, names[i]) == 0) return true;
    if (len == 4 && (strncmp(up, "COM", 3) == 0 || strncmp(up, "LPT", 3) == 0) &&
        up[3] >= '1' && up[3] <= '9')
        return true;
    return false;
}

/* Position of the extension dot (".epub"), or the string length if none. */
static size_t ext_start(const char *s, size_t len)
{
    for (size_t i = len; i > 1; i--) {
        if (s[i - 1] == '.') {
            size_t ext_len = len - (i - 1);
            return (ext_len >= 2 && ext_len <= 8) ? i - 1 : len;
        }
    }
    return len;
}

/* Largest cut <= want that does not split a UTF-8 sequence. */
static size_t utf8_cut(const char *s, size_t len, size_t want)
{
    if (want >= len) return len;
    while (want > 0 && ((unsigned char)s[want] & 0xC0) == 0x80) want--;
    return want;
}

static void trim_edges(char *s)
{
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '.')) s[--len] = '\0';
    size_t lead = 0;
    while (s[lead] == ' ' || s[lead] == '.') lead++;
    if (lead) memmove(s, s + lead, strlen(s + lead) + 1);
}

bb_status bb_filename_sanitize(const char *in, size_t max_bytes, char *out, size_t out_size)
{
    if (!in || !out || max_bytes < 8 || out_size <= max_bytes) return BB_ERR_INVALID_ARG;

    const char *base = in;
    for (const char *p = in; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;

    /* pass 1: character-level cleanup into a bounded scratch buffer */
    char tmp[512];
    size_t t = 0;
    size_t in_len = strlen(base);
    for (size_t i = 0; i < in_len && t + 4 < sizeof tmp;) {
        unsigned char c = (unsigned char)base[i];
        size_t n = utf8_seq_len((const unsigned char *)base + i, in_len - i);
        if (n == 0 || (n == 1 && is_bad_char(c))) {
            tmp[t++] = '_';
            i++;
        } else {
            memcpy(tmp + t, base + i, n);
            t += n;
            i += n;
        }
    }
    tmp[t] = '\0';
    trim_edges(tmp);
    if (tmp[0] == '\0') return BB_ERR_INVALID_ARG;

    /* pass 2: reserved names ("con.txt" -> "_con.txt") */
    size_t len = strlen(tmp);
    size_t stem_end = 0;
    while (stem_end < len && tmp[stem_end] != '.') stem_end++;
    if (is_reserved_stem(tmp, stem_end) && len + 1 < sizeof tmp) {
        memmove(tmp + 1, tmp, len + 1);
        tmp[0] = '_';
        len++;
    }

    /* pass 3: truncate, keeping the extension */
    if (len > max_bytes) {
        size_t ext = ext_start(tmp, len);
        size_t ext_len = len - ext;
        size_t budget = max_bytes > ext_len ? max_bytes - ext_len : 0;
        size_t cut = utf8_cut(tmp, ext, budget);
        memmove(tmp + cut, tmp + ext, ext_len + 1);
        len = cut + ext_len;
        /* the cut may leave a trailing space/dot before the extension */
        while (cut > 0 && (tmp[cut - 1] == ' ' || tmp[cut - 1] == '.')) {
            memmove(tmp + cut - 1, tmp + cut, strlen(tmp + cut) + 1);
            cut--;
            len--;
        }
        if (cut == 0) return BB_ERR_INVALID_ARG;
    }
    if (len == 0 || len >= out_size) return BB_ERR_INVALID_ARG;
    memcpy(out, tmp, len + 1);
    return BB_OK;
}

bool bb_filename_ext_allowed(const char *name)
{
    static const char *const allowed[] = {".epub", ".pdf", ".mobi"};
    if (!name) return false;
    size_t len = strlen(name);
    for (size_t i = 0; i < sizeof allowed / sizeof allowed[0]; i++) {
        size_t el = strlen(allowed[i]);
        if (len <= el) continue;
        const char *tail = name + len - el;
        size_t k = 0;
        for (; k < el; k++) {
            char c = tail[k];
            if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
            if (c != allowed[i][k]) break;
        }
        if (k == el) return true;
    }
    return false;
}

bb_status bb_filename_make_unique(char *name, size_t name_size, size_t max_bytes,
                                  bb_exists_fn exists, void *ctx)
{
    if (!name || !exists || name_size <= max_bytes) return BB_ERR_INVALID_ARG;
    if (!exists(name, ctx)) return BB_OK;

    char orig[512];
    size_t len = strlen(name);
    if (len >= sizeof orig) return BB_ERR_INVALID_ARG;
    memcpy(orig, name, len + 1);
    size_t ext = ext_start(orig, len);
    size_t ext_len = len - ext;

    for (int n = 1; n <= 99; n++) {
        char suffix[16];
        int sl = snprintf(suffix, sizeof suffix, " (%d)", n);
        size_t fixed = (size_t)sl + ext_len;
        if (fixed >= max_bytes) return BB_ERR_INVALID_ARG;
        size_t cut = utf8_cut(orig, ext, max_bytes - fixed);
        char cand[512];
        int w = snprintf(cand, sizeof cand, "%.*s%s%s", (int)cut, orig, suffix, orig + ext);
        if (w < 0 || (size_t)w >= name_size) return BB_ERR_TOO_BIG;
        if (!exists(cand, ctx)) {
            memcpy(name, cand, (size_t)w + 1);
            return BB_OK;
        }
    }
    return BB_ERR_CONFLICT;
}
