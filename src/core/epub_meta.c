/* SPDX-License-Identifier: LicenseRef-TBD */
#include "epub_meta.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#define NPOS ((size_t)-1)
#define TAIL_MAX 66000u              /* 22-byte EOCD + the longest possible 65535-byte comment */
#define CD_MAX (4u * 1024 * 1024)
#define CD_ENTRIES_MAX 5000u
#define XML_CAP (1024u * 1024)
#define COVER_C_CAP 1500000u
#define COVER_U_CAP 6000000u
#define PATH_LEN 512
#define LOCAL_GUESS 64               /* extra bytes read with an entry in case the local extra field is larger */

typedef struct zent {
    uint32_t flags, method, csize, usize, lho, name_len, extra_len;
} zent;

static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return le16(p) | (le16(p + 2) << 16); }

static bb_status rd(const bb_epub_src *s, int64_t off, void *dst, size_t len)
{
    if (s->cancel && *s->cancel) return BB_ERR_CANCELLED;
    if (off < 0 || off > s->size || (uint64_t)len > (uint64_t)(s->size - off)) return BB_ERR_PARSE;
    return s->read(s->ctx, off, dst, len);
}

/* ------------------------------------------------------------------ ZIP */

static bool zip_find(const uint8_t *cd, size_t cd_len, uint32_t count, const char *name, size_t name_len, zent *e)
{
    size_t p = 0;
    if (count > CD_ENTRIES_MAX) count = CD_ENTRIES_MAX;
    for (uint32_t i = 0; i < count; i++) {
        if (cd_len - p < 46 || le32(cd + p) != 0x02014b50u) return false;
        size_t nl = le16(cd + p + 28), xl = le16(cd + p + 30), cl = le16(cd + p + 32);
        if (46 + nl + xl + cl > cd_len - p) return false;
        if (nl == name_len && memcmp(cd + p + 46, name, nl) == 0) {
            e->flags = le16(cd + p + 8);
            e->method = le16(cd + p + 10);
            e->csize = le32(cd + p + 20);
            e->usize = le32(cd + p + 24);
            e->name_len = (uint32_t)nl;
            e->extra_len = (uint32_t)xl;
            e->lho = le32(cd + p + 42);
            return true;
        }
        p += 46 + nl + xl + cl;
    }
    return false;
}

/* Returns the entry's uncompressed bytes in a malloc'd buffer with one spare NUL byte. */
static bb_status zip_read(const bb_epub_src *s, const zent *e, uint32_t cap_c, uint32_t cap_u, uint8_t **out, size_t *out_len)
{
    if ((e->flags & 1) || (e->method != 0 && e->method != 8)) return BB_ERR_PARSE;
    if (e->usize > cap_u || e->csize > cap_c) return BB_ERR_TOO_BIG;
    if (e->method == 0 && e->csize != e->usize) return BB_ERR_PARSE;
    int64_t off = e->lho;
    if (off > s->size || s->size - off < 30) return BB_ERR_PARSE;
    int64_t avail = s->size - off;

    size_t want = 30 + (size_t)e->name_len + e->extra_len + LOCAL_GUESS + e->csize;
    if ((int64_t)want > avail) want = (size_t)avail;
    uint8_t *buf = malloc(want);
    if (!buf) return BB_ERR_NOMEM;
    bb_status st = rd(s, off, buf, want);
    if (st != BB_OK) {
        free(buf);
        return st;
    }
    if (le32(buf) != 0x04034b50u) {
        free(buf);
        return BB_ERR_PARSE;
    }
    int64_t data_off = 30 + (int64_t)le16(buf + 26) + le16(buf + 28);
    if (data_off > avail || (int64_t)e->csize > avail - data_off) {
        free(buf);
        return BB_ERR_PARSE;
    }
    const uint8_t *data = buf + data_off;
    uint8_t *extra = NULL;
    if ((uint64_t)data_off + e->csize > want) { /* the local header was longer than guessed */
        extra = malloc(e->csize ? e->csize : 1);
        if (!extra) {
            free(buf);
            return BB_ERR_NOMEM;
        }
        st = rd(s, off + data_off, extra, e->csize);
        if (st != BB_OK) {
            free(buf);
            free(extra);
            return st;
        }
        data = extra;
    }

    uint8_t *res = malloc((size_t)e->usize + 1);
    if (!res) {
        free(buf);
        free(extra);
        return BB_ERR_NOMEM;
    }
    bool ok = true;
    if (e->method == 0) {
        memcpy(res, data, e->usize);
    } else if (e->usize > 0) {
        z_stream z;
        memset(&z, 0, sizeof z);
        if (inflateInit2(&z, -15) != Z_OK) {
            ok = false;
        } else {
            z.next_in = (Bytef *)(uintptr_t)data;
            z.avail_in = e->csize;
            z.next_out = res;
            z.avail_out = e->usize;
            ok = inflate(&z, Z_FINISH) == Z_STREAM_END && z.total_out == e->usize;
            inflateEnd(&z);
        }
    }
    free(buf);
    free(extra);
    if (!ok) {
        free(res);
        return BB_ERR_PARSE;
    }
    res[e->usize] = '\0';
    *out = res;
    *out_len = e->usize;
    return BB_OK;
}

/* ------------------------------------------------------------------ XML */

typedef struct xtag {
    size_t start, name_end, gt;
} xtag;

typedef struct sink {
    char *d;
    size_t cap, o;
    bool sp;
} sink;

static bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static size_t find_str(const char *h, size_t hl, size_t from, const char *needle)
{
    size_t nl = strlen(needle);
    for (size_t i = from; i + nl <= hl; i++)
        if (h[i] == needle[0] && memcmp(h + i, needle, nl) == 0) return i;
    return NPOS;
}

/* Index of the '>' closing the tag whose name ends at i, skipping quoted values. */
static size_t tag_gt(const char *b, size_t n, size_t i)
{
    char q = 0;
    for (; i < n; i++) {
        if (q) {
            if (b[i] == q) q = 0;
        } else if (b[i] == '"' || b[i] == '\'') {
            q = b[i];
        } else if (b[i] == '>') {
            return i;
        }
    }
    return NPOS;
}

/* Finds the next opening tag whose local name (after any "prefix:") is `want`. */
static bool find_tag(const char *b, size_t n, size_t i, const char *want, xtag *t)
{
    size_t wl = strlen(want);
    while (i < n) {
        const char *lt = memchr(b + i, '<', n - i);
        if (!lt) return false;
        i = (size_t)(lt - b);
        if (i + 1 >= n) return false;
        if (b[i + 1] == '!' || b[i + 1] == '?') {
            const char *end = b[i + 1] == '?' ? "?>" : (n - i >= 4 && memcmp(b + i, "<!--", 4) == 0) ? "-->" : ">";
            size_t e = find_str(b, n, i + 2, end);
            if (e == NPOS) return false;
            i = e + strlen(end);
            continue;
        }
        if (b[i + 1] == '/') {
            i += 2;
            continue;
        }
        size_t j = i + 1;
        while (j < n && !is_ws(b[j]) && b[j] != '/' && b[j] != '>') j++;
        size_t gt = tag_gt(b, n, j);
        if (gt == NPOS) return false;
        const char *nm = b + i + 1;
        size_t nl = j - (i + 1);
        const char *colon = memchr(nm, ':', nl);
        if (colon) {
            nl -= (size_t)(colon + 1 - nm);
            nm = colon + 1;
        }
        if (nl == wl && memcmp(nm, want, wl) == 0) {
            t->start = i;
            t->name_end = j;
            t->gt = gt;
            return true;
        }
        i = gt + 1;
    }
    return false;
}

static bool sink_put(sink *s, const char *bytes, size_t n)
{
    bool space = s->sp && s->o > 0;
    if (s->o + (space ? 1 : 0) + n + 1 > s->cap) return false;
    if (space) s->d[s->o++] = ' ';
    s->sp = false;
    memcpy(s->d + s->o, bytes, n);
    s->o += n;
    return true;
}

static bool sink_cp(sink *s, uint32_t cp)
{
    char u[4];
    size_t n;
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return true;
    if (cp < 0x80) {
        u[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        u[0] = (char)(0xC0 | (cp >> 6));
        u[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        u[0] = (char)(0xE0 | (cp >> 12));
        u[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        u[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        u[0] = (char)(0xF0 | (cp >> 18));
        u[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        u[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        u[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    return sink_put(s, u, n);
}

/* Length of the valid UTF-8 sequence at p, or 0. */
static size_t u8len(const unsigned char *p, size_t n)
{
    size_t l = p[0] < 0x80 ? 1 : (p[0] >= 0xC2 && p[0] <= 0xDF) ? 2 : (p[0] >= 0xE0 && p[0] <= 0xEF) ? 3 : (p[0] >= 0xF0 && p[0] <= 0xF4) ? 4 : 0;
    if (l == 0 || l > n) return 0;
    for (size_t i = 1; i < l; i++)
        if ((p[i] & 0xC0) != 0x80) return 0;
    return l;
}

/* Decodes the entity at p ("&...") into the sink; returns bytes consumed, 0 when it is not one. */
static size_t entity(sink *s, const char *p, size_t n, bool *full)
{
    size_t semi = NPOS;
    for (size_t i = 1; i < n && i < 12; i++)
        if (p[i] == ';') {
            semi = i;
            break;
        }
    if (semi == NPOS) return 0;
    const char *b = p + 1;
    size_t bl = semi - 1;
    uint32_t cp = 0;
    if (bl == 3 && !memcmp(b, "amp", 3)) cp = '&';
    else if (bl == 2 && !memcmp(b, "lt", 2)) cp = '<';
    else if (bl == 2 && !memcmp(b, "gt", 2)) cp = '>';
    else if (bl == 4 && !memcmp(b, "quot", 4)) cp = '"';
    else if (bl == 4 && !memcmp(b, "apos", 4)) cp = '\'';
    else if (bl >= 2 && b[0] == '#') {
        int base = 10;
        size_t i = 1;
        if (b[1] == 'x' || b[1] == 'X') {
            base = 16;
            i = 2;
        }
        if (i >= bl) return 0;
        for (; i < bl; i++) {
            int d = b[i] >= '0' && b[i] <= '9' ? b[i] - '0' : base == 16 && b[i] >= 'a' && b[i] <= 'f' ? b[i] - 'a' + 10 : base == 16 && b[i] >= 'A' && b[i] <= 'F' ? b[i] - 'A' + 10 : -1;
            if (d < 0) return 0;
            cp = cp * (uint32_t)base + (uint32_t)d;
            if (cp > 0x10FFFF) cp = 0x110000;
        }
    } else {
        return 0;
    }
    if (cp == '\t' || cp == '\n' || cp == '\r' || cp == ' ') s->sp = true;
    else if (!sink_cp(s, cp)) *full = true;
    return semi + 1;
}

/* Text with tags stripped, entities decoded, whitespace collapsed; stops cleanly when full. */
static void feed(sink *s, const char *p, size_t n, bool markup)
{
    size_t i = 0;
    bool full = false;
    while (i < n && !full) {
        unsigned char c = (unsigned char)p[i];
        if (is_ws((char)c)) {
            s->sp = true;
            i++;
        } else if (markup && c == '<') {
            if (n - i >= 9 && memcmp(p + i, "<![CDATA[", 9) == 0) {
                size_t e = find_str(p, n, i + 9, "]]>");
                size_t stop = e == NPOS ? n : e;
                feed(s, p + i + 9, stop - (i + 9), false);
                i = e == NPOS ? n : e + 3;
            } else {
                const char *gt = memchr(p + i, '>', n - i);
                i = gt ? (size_t)(gt - p) + 1 : n;
            }
        } else if (markup && c == '&') {
            size_t used = entity(s, p + i, n - i, &full);
            if (used) {
                i += used;
            } else {
                full = !sink_put(s, "&", 1);
                i++;
            }
        } else if (c < 0x20) {
            i++;
        } else {
            size_t l = u8len((const unsigned char *)p + i, n - i);
            if (l == 0) {
                i++;
            } else {
                full = !sink_put(s, p + i, l);
                i += l;
            }
        }
    }
}

static void decode_into(const char *p, size_t n, char *out, size_t cap)
{
    sink s = {out, cap, 0, false};
    out[0] = '\0';
    feed(&s, p, n, true);
    out[s.o] = '\0';
}

static bool xml_attr(const char *b, const xtag *t, const char *want, char *out, size_t cap)
{
    size_t i = t->name_end, end = t->gt, wl = strlen(want);
    while (i < end) {
        while (i < end && (is_ws(b[i]) || b[i] == '/')) i++;
        size_t ns = i;
        while (i < end && !is_ws(b[i]) && b[i] != '=' && b[i] != '/') i++;
        size_t nl = i - ns;
        while (i < end && is_ws(b[i])) i++;
        if (i >= end || b[i] != '=') continue;
        i++;
        while (i < end && is_ws(b[i])) i++;
        if (i >= end) break;
        size_t vs, ve;
        if (b[i] == '"' || b[i] == '\'') {
            const char *q = memchr(b + i + 1, b[i], end - (i + 1));
            vs = i + 1;
            ve = q ? (size_t)(q - b) : end;
            i = ve + 1;
        } else {
            vs = i;
            while (i < end && !is_ws(b[i])) i++;
            ve = i;
        }
        if (nl == wl && memcmp(b + ns, want, wl) == 0) {
            decode_into(b + vs, ve - vs, out, cap);
            return true;
        }
    }
    return false;
}

static void text_of(const char *b, size_t n, const char *want, char *out, size_t cap)
{
    size_t pos = 0;
    xtag t;
    out[0] = '\0';
    while (find_tag(b, n, pos, want, &t)) {
        pos = t.gt + 1;
        if (b[t.gt - 1] == '/') continue;
        size_t end = find_str(b, n, pos, "</");
        decode_into(b + pos, (end == NPOS ? n : end) - pos, out, cap);
        if (out[0]) return;
    }
}

/* ------------------------------------------------------------------ paths and cover */

static void percent_decode(char *s)
{
    char *o = s;
    for (const char *p = s; *p; p++) {
        if (p[0] == '%' && p[1] && p[2]) {
            int hi = p[1] >= '0' && p[1] <= '9' ? p[1] - '0' : (p[1] | 32) >= 'a' && (p[1] | 32) <= 'f' ? (p[1] | 32) - 'a' + 10 : -1;
            int lo = p[2] >= '0' && p[2] <= '9' ? p[2] - '0' : (p[2] | 32) >= 'a' && (p[2] | 32) <= 'f' ? (p[2] | 32) - 'a' + 10 : -1;
            if (hi >= 0 && lo >= 0 && (hi | lo)) {
                *o++ = (char)(hi * 16 + lo);
                p += 2;
                continue;
            }
        }
        *o++ = *p;
    }
    *o = '\0';
}

/* dir ("" or "a/b/") + href -> normalised zip entry name; false when it escapes the archive root. */
static bool resolve(const char *dir, const char *href, bool decode, char *out, size_t cap)
{
    char tmp[PATH_LEN];
    size_t hl = strcspn(href, "#?");
    if (hl >= sizeof tmp || hl == 0 || strstr(href, "://")) return false;
    memcpy(tmp, href, hl);
    tmp[hl] = '\0';
    if (decode) percent_decode(tmp);

    char joined[2 * PATH_LEN];
    if (tmp[0] == '/') snprintf(joined, sizeof joined, "%s", tmp + 1);
    else snprintf(joined, sizeof joined, "%s%s", dir, tmp);

    size_t o = 0;
    const char *p = joined;
    while (*p) {
        size_t sl = strcspn(p, "/");
        if (sl == 0 || (sl == 1 && p[0] == '.')) {
            /* skip */
        } else if (sl == 2 && p[0] == '.' && p[1] == '.') {
            while (o > 0 && out[o - 1] != '/') o--;
            if (o == 0) return false;
            o--; /* the separator */
            while (o > 0 && out[o - 1] != '/') o--;
        } else {
            if (o + sl + 2 > cap) return false;
            memcpy(out + o, p, sl);
            o += sl;
            out[o++] = '/';
        }
        p += sl;
        if (*p == '/') p++;
    }
    if (o == 0) return false;
    out[o - 1] = '\0';
    return true;
}

static bool has_token(const char *list, const char *tok)
{
    size_t tl = strlen(tok);
    for (const char *p = list; *p;) {
        while (is_ws(*p)) p++;
        size_t l = strcspn(p, " \t\r\n");
        if (l == tl && memcmp(p, tok, tl) == 0) return true;
        p += l;
    }
    return false;
}

static bool find_cover_href(const char *opf, size_t n, char *href, size_t cap)
{
    char cid[128] = "";
    xtag t;
    size_t pos = 0;
    while (find_tag(opf, n, pos, "meta", &t)) {
        pos = t.gt + 1;
        char name[16];
        if (xml_attr(opf, &t, "name", name, sizeof name) && strcmp(name, "cover") == 0 && xml_attr(opf, &t, "content", cid, sizeof cid)) break;
        cid[0] = '\0';
    }

    int best = 0;
    pos = 0;
    while (find_tag(opf, n, pos, "item", &t)) {
        pos = t.gt + 1;
        char id[128] = "", mt[64] = "", props[128] = "", h[PATH_LEN];
        xml_attr(opf, &t, "id", id, sizeof id);
        xml_attr(opf, &t, "media-type", mt, sizeof mt);
        if (mt[0] && strncmp(mt, "image/", 6) != 0) continue;
        int prio = 0;
        if (cid[0] && strcmp(id, cid) == 0) {
            prio = 3;
        } else {
            xml_attr(opf, &t, "properties", props, sizeof props);
            if (has_token(props, "cover-image")) prio = 2;
            else if (mt[0] && (strcmp(id, "cover") == 0 || strcmp(id, "cover-image") == 0)) prio = 1;
        }
        if (prio <= best || !xml_attr(opf, &t, "href", h, sizeof h) || !h[0]) continue;
        snprintf(href, cap, "%s", h);
        best = prio;
        if (best == 3) break;
    }
    return best > 0;
}

static bb_status load_cover(const bb_epub_src *s, const uint8_t *cd, size_t cd_len, uint32_t count, const char *dir, const char *href, uint8_t **out, size_t *out_len)
{
    char name[PATH_LEN];
    zent e;
    bool found = false;
    for (int decode = 1; decode >= 0 && !found; decode--)
        found = resolve(dir, href, decode, name, sizeof name) && zip_find(cd, cd_len, count, name, strlen(name), &e);
    if (!found) return BB_ERR_NOT_FOUND;
    return zip_read(s, &e, COVER_C_CAP, COVER_U_CAP, out, out_len);
}

/* ------------------------------------------------------------------ entry point */

static bb_status read_meta(const bb_epub_src *s, bool want_cover, bb_epub_meta *out)
{
    uint8_t *tail = NULL, *cd_buf = NULL, *raw = NULL;
    size_t raw_len = 0;
    bb_status st;

    if (s->size < 22) return BB_ERR_PARSE;
    size_t tail_len = s->size < (int64_t)TAIL_MAX ? (size_t)s->size : TAIL_MAX;
    int64_t tail_off = s->size - (int64_t)tail_len;
    tail = malloc(tail_len);
    if (!tail) return BB_ERR_NOMEM;
    if ((st = rd(s, tail_off, tail, tail_len)) != BB_OK) goto done;

    size_t eocd = NPOS;
    for (size_t p = tail_len - 22 + 1; p-- > 0;)
        if (le32(tail + p) == 0x06054b50u && p + 22 + le16(tail + p + 20) <= tail_len) {
            eocd = p;
            break;
        }
    st = BB_ERR_PARSE;
    if (eocd == NPOS) goto done;
    const uint8_t *e = tail + eocd;
    uint32_t count = le16(e + 10), cd_size = le32(e + 12), cd_off = le32(e + 16);
    if (le16(e + 4) != 0 || le16(e + 6) != 0 || count == 0 || count == 0xFFFF || cd_size == 0xFFFFFFFFu || cd_off == 0xFFFFFFFFu) goto done;
    if (cd_size > CD_MAX || (int64_t)cd_off > s->size || (int64_t)cd_size > s->size - (int64_t)cd_off) goto done;

    const uint8_t *cd;
    if ((int64_t)cd_off >= tail_off) {
        cd = tail + (cd_off - tail_off);
    } else {
        cd_buf = malloc(cd_size);
        if (!cd_buf) {
            st = BB_ERR_NOMEM;
            goto done;
        }
        if ((st = rd(s, cd_off, cd_buf, cd_size)) != BB_OK) goto done;
        cd = cd_buf;
    }

    zent ent;
    char opf_path[PATH_LEN];
    if (!zip_find(cd, cd_size, count, "META-INF/container.xml", 22, &ent)) {
        st = BB_ERR_PARSE;
        goto done;
    }
    if ((st = zip_read(s, &ent, XML_CAP, XML_CAP, &raw, &raw_len)) != BB_OK) goto done;
    xtag t;
    st = BB_ERR_PARSE;
    if (!find_tag((char *)raw, raw_len, 0, "rootfile", &t) || !xml_attr((char *)raw, &t, "full-path", opf_path, sizeof opf_path) || !opf_path[0]) goto done;
    free(raw);
    raw = NULL;

    if (!zip_find(cd, cd_size, count, opf_path, strlen(opf_path), &ent)) goto done;
    if ((st = zip_read(s, &ent, XML_CAP, XML_CAP, &raw, &raw_len)) != BB_OK) goto done;

    text_of((char *)raw, raw_len, "title", out->title, sizeof out->title);
    text_of((char *)raw, raw_len, "creator", out->author, sizeof out->author);

    if (want_cover) {
        char href[PATH_LEN];
        char *slash = strrchr(opf_path, '/');
        if (slash) slash[1] = '\0';
        else opf_path[0] = '\0';
        if (find_cover_href((char *)raw, raw_len, href, sizeof href)) {
            bb_status cs = load_cover(s, cd, cd_size, count, opf_path, href, &out->cover, &out->cover_len);
            if (cs == BB_ERR_CANCELLED) {
                st = cs;
                goto done;
            }
        }
    }
    st = BB_OK;

done:
    free(tail);
    free(cd_buf);
    free(raw);
    return st;
}

bb_status bb_epub_read_meta(const bb_epub_src *src, bool want_cover, bb_epub_meta *out)
{
    if (!src || !src->read || !out) return BB_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    bb_status st = read_meta(src, want_cover, out);
    if (st != BB_OK) {
        bb_epub_meta_free(out);
        memset(out, 0, sizeof *out);
    }
    return st;
}

void bb_epub_meta_free(bb_epub_meta *m)
{
    if (!m) return;
    free(m->cover);
    m->cover = NULL;
    m->cover_len = 0;
}
