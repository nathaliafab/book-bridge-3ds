/* SPDX-License-Identifier: LicenseRef-TBD */
#include "progress.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "buffer.h"
#include "library.h"
#include "url.h"

#define NPOS ((size_t)-1)
#define KR_MAX_BYTES (1024 * 1024)   /* KOReader metadata with many highlights can be big */
#define EPC_MAX_INDEX (4u * 1024 * 1024)
#define EPC_MAX_PAGES 50000u         /* the limit 3DSlibris itself enforces */
#define XML_FIELD_MAX 300            /* longest file or folder name we look for */

static size_t find_at(const char *h, size_t hl, size_t from, const char *needle)
{
    size_t nl = strlen(needle);
    if (nl == 0 || hl < nl) return NPOS;
    for (size_t i = from; i + nl <= hl; i++)
        if (h[i] == needle[0] && memcmp(h + i, needle, nl) == 0) return i;
    return NPOS;
}

static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return le16(p) | (le16(p + 2) << 16); }

/* ------------------------------------------------------------------ pages <-> percent */

uint32_t bb_progress_to_page(double percent, uint32_t pages)
{
    if (pages == 0) return 1;
    if (percent < 0) percent = 0;
    if (percent > 1) percent = 1;
    uint32_t p = (uint32_t)(percent * (double)pages + 0.5);
    if (p < 1) p = 1;
    if (p > pages) p = pages;
    return p;
}

double bb_progress_from_page(uint32_t page, uint32_t pages)
{
    if (pages == 0) return 0.0;
    if (page > pages) page = pages;
    return (double)page / (double)pages;
}

/* ------------------------------------------------------------------ KOReader */

bb_status bb_kr_parse(const char *lua, size_t len, bb_kr_meta *out)
{
    if (!lua || !out) return BB_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    size_t k = find_at(lua, len, 0, "\"percent_finished\"");
    if (k == NPOS) return BB_ERR_PARSE;
    size_t i = k + strlen("\"percent_finished\"");
    while (i < len && (lua[i] == ']' || lua[i] == ' ' || lua[i] == '=' || lua[i] == '\t')) i++;
    char num[32];
    size_t n = 0;
    while (i < len && n + 1 < sizeof num && lua[i] && (isdigit((unsigned char)lua[i]) || strchr(".eE+-", lua[i])))
        num[n++] = lua[i++];
    num[n] = '\0';
    if (n == 0) return BB_ERR_PARSE;
    char *end = NULL;
    double v = strtod(num, &end);
    if (end == num || v < 0.0 || v > 1.0) return BB_ERR_PARSE;
    out->percent = v;

    size_t props = find_at(lua, len, 0, "\"doc_props\"");
    if (props != NPOS) {
        size_t t = find_at(lua, len, props, "[\"title\"] = \"");
        if (t != NPOS) {
            size_t s = t + strlen("[\"title\"] = \""), o = 0;
            while (s < len && lua[s] != '"' && o + 1 < sizeof out->title) {
                if (lua[s] == '\\' && s + 1 < len) s++; /* \" and \\ */
                out->title[o++] = lua[s++];
            }
            out->title[o] = '\0';
        }
    }
    return BB_OK;
}

size_t bb_kr_build(char *out, size_t cap, double percent)
{
    if (percent < 0) percent = 0;
    if (percent > 1) percent = 1;
    int n = snprintf(out, cap,
                     "-- Written by Book Bridge 3DS: the reading position was carried over from the 3DS.\n"
                     "return {\n"
                     "    [\"last_percent\"] = %.6f,\n"
                     "    [\"percent_finished\"] = %.6f,\n"
                     "    [\"summary\"] = {\n"
                     "        [\"status\"] = \"%s\",\n"
                     "    },\n"
                     "}\n",
                     percent, percent, percent >= 0.999 ? "complete" : "reading");
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}

bb_status bb_kr_meta_path(const char *book_path, char *out, size_t out_size)
{
    if (!book_path || !out) return BB_ERR_INVALID_ARG;
    char sdr[BB_PATH_MAX_LEN + 1];
    bb_status r = bb_library_sdr_path(book_path, sdr, sizeof sdr);
    if (r != BB_OK) return r;
    const char *dot = strrchr(book_path, '.');
    char ext[16];
    size_t n = 0;
    for (const char *p = dot + 1; *p && n + 1 < sizeof ext; p++) ext[n++] = (char)tolower((unsigned char)*p);
    ext[n] = '\0';
    int w = snprintf(out, out_size, "%s/metadata.%s.lua", sdr, ext);
    return (w > 0 && (size_t)w < out_size) ? bb_path_is_valid(out) ? BB_OK : BB_ERR_INVALID_ARG : BB_ERR_TOO_BIG;
}

static bool only_200(int status, int64_t content_length, void *ctx)
{
    (void)content_length;
    (void)ctx;
    return status == 200;
}

/* Downloads a small text file into a malloc'd, NUL-terminated buffer. BB_ERR_NOT_FOUND if it is missing. */
static bb_status download_text(bb_api *api, const char *path, char **text, size_t *len)
{
    bb_buf b;
    bb_buf_init(&b, KR_MAX_BYTES);
    bb_download_sink sink = {bb_buf_write, only_200, NULL, &b};
    bb_status r = bb_api_download(api, path, -1, &sink);
    if (r == BB_OK) {
        const char *s = bb_buf_cstr(&b);
        char *copy = s ? malloc(b.len + 1) : NULL;
        if (!copy) {
            r = BB_ERR_NOMEM;
        } else {
            memcpy(copy, s, b.len + 1);
            *text = copy;
            *len = b.len;
        }
    } else if (b.overflow) {
        r = BB_ERR_TOO_BIG;
    }
    bb_buf_free(&b);
    return r;
}

bb_status bb_kr_fetch(bb_api *api, const char *meta_path, bb_kr_meta *out)
{
    char *text = NULL;
    size_t len = 0;
    bb_status r = download_text(api, meta_path, &text, &len);
    if (r != BB_OK) return r;
    r = bb_kr_parse(text, len, out);
    free(text);
    return r;
}

/* Replaces the number after key (["percent_finished"] = 0.13,) inside b[0..*len). False when key is absent. */
static bool replace_num(char *b, size_t *len, size_t cap, const char *key, const char *text)
{
    size_t k = find_at(b, *len, 0, key);
    if (k == NPOS) return false;
    size_t s = k + strlen(key);
    while (s < *len && (b[s] == ']' || b[s] == ' ' || b[s] == '=' || b[s] == '\t')) s++;
    size_t e = s;
    while (e < *len && b[e] && (isdigit((unsigned char)b[e]) || strchr(".eE+-", b[e]))) e++;
    size_t tl = strlen(text);
    if (*len - (e - s) + tl + 1 > cap) return false;
    memmove(b + s + tl, b + e, *len - e);
    memcpy(b + s, text, tl);
    *len = *len - (e - s) + tl;
    return true;
}

/* Removes the whole line that contains key. */
static void drop_line_with(char *b, size_t *len, const char *key)
{
    size_t k = find_at(b, *len, 0, key);
    if (k == NPOS) return;
    size_t s = k, e = k;
    while (s > 0 && b[s - 1] != '\n') s--;
    while (e < *len && b[e] != '\n') e++;
    if (e < *len) e++;
    memmove(b + s, b + e, *len - e);
    *len -= e - s;
}

/* Adds a line right after the first "{" line. */
static bool insert_after_open(char *b, size_t *len, size_t cap, const char *line)
{
    size_t k = find_at(b, *len, 0, "{\n");
    size_t ll = strlen(line);
    if (k == NPOS || *len + ll + 1 > cap) return false;
    memmove(b + k + 2 + ll, b + k + 2, *len - (k + 2));
    memcpy(b + k + 2, line, ll);
    *len += ll;
    return true;
}

bb_status bb_kr_patch(const char *lua, size_t len, double percent, char **out, size_t *out_len)
{
    if (!lua || !out || !out_len) return BB_ERR_INVALID_ARG;
    if (percent < 0) percent = 0;
    if (percent > 1) percent = 1;
    size_t cap = len + 256, n = len;
    char *b = malloc(cap + 1);
    if (!b) return BB_ERR_NOMEM;
    memcpy(b, lua, len);
    b[n] = '\0';
    char num[32], line[96];
    snprintf(num, sizeof num, "%.6f", percent);
    drop_line_with(b, &n, "\"last_xpointer\"");
    static const char *const keys[2] = {"percent_finished", "last_percent"};
    bool ok = true;
    for (int i = 0; i < 2 && ok; i++) {
        char key[40];
        snprintf(key, sizeof key, "\"%s\"", keys[i]);
        if (!replace_num(b, &n, cap, key, num)) {
            snprintf(line, sizeof line, "    [\"%s\"] = %s,\n", keys[i], num);
            ok = insert_after_open(b, &n, cap, line);
        }
    }
    if (!ok) {
        free(b);
        return BB_ERR_PARSE;
    }
    b[n] = '\0';
    *out = b;
    *out_len = n;
    return BB_OK;
}

typedef struct mem_src {
    const char *p;
    size_t left;
} mem_src;

static size_t mem_read(void *dst, size_t cap, void *ctx)
{
    mem_src *m = ctx;
    size_t n = m->left < cap ? m->left : cap;
    memcpy(dst, m->p, n);
    m->p += n;
    m->left -= n;
    return n;
}

bb_status bb_kr_write(bb_api *api, const char *meta_path, double percent)
{
    char *text = NULL, *out = NULL;
    size_t len = 0, out_len = 0;
    bool overwrite = false;
    bb_status r = download_text(api, meta_path, &text, &len);
    if (r == BB_OK) { /* the Kindle already has one: change only the position */
        r = bb_kr_patch(text, len, percent, &out, &out_len);
        free(text);
        overwrite = true;
    } else if (r == BB_ERR_NOT_FOUND) { /* none yet: create a minimal one */
        out = malloc(512);
        out_len = out ? bb_kr_build(out, 512, percent) : 0;
        r = out_len ? BB_OK : BB_ERR_NOMEM;
    }
    if (r != BB_OK) {
        free(out);
        return r;
    }
    mem_src src = {out, out_len};
    r = bb_api_upload(api, meta_path, mem_read, &src, (int64_t)out_len, NULL, NULL, overwrite);
    free(out);
    return r;
}

/* ------------------------------------------------------------------ 3DSlibris page cache */

static bool read_full(bb_fs *fs, void *h, void *dst, size_t n)
{
    size_t off = 0;
    while (off < n) {
        size_t got = 0;
        if (fs->read(fs->ctx, h, (uint8_t *)dst + off, n - off, &got) != BB_OK || got == 0) return false;
        off += got;
    }
    return true;
}

static bool skip_bytes(bb_fs *fs, void *h, uint64_t n)
{
    uint8_t buf[2048];
    while (n > 0) {
        size_t c = n > sizeof buf ? sizeof buf : (size_t)n;
        if (!read_full(fs, h, buf, c)) return false;
        n -= c;
    }
    return true;
}

bb_status bb_dsl_epc_probe(bb_fs *fs, const char *epc_path, const char *title, uint32_t *pages)
{
    return bb_dsl_epc_probe_ex(fs, epc_path, title, pages, NULL);
}

bb_status bb_dsl_epc_probe_ex(bb_fs *fs, const char *epc_path, const char *title, uint32_t *pages,
                              uint32_t *version_out)
{
    if (!fs || !epc_path || !title || !pages) return BB_ERR_INVALID_ARG;
    size_t tl = strlen(title);
    if (tl == 0 || tl > 200) return BB_ERR_NOT_FOUND;
    void *h = NULL;
    if (fs->open_read(fs->ctx, epc_path, &h) != BB_OK) return BB_ERR_IO;
    bb_status result = BB_ERR_NOT_FOUND;
    uint8_t hd[32];
    if (!read_full(fs, h, hd, sizeof hd) || memcmp(hd, "GCPE", 4) != 0) goto done;
    uint32_t version = le16(hd + 4), np = le32(hd + 8);
    if (np == 0 || np > EPC_MAX_PAGES) goto done;

    if (version == 25) {
        /* header: u64 index_offset at 16, u32 index_size at 24; the index (with the title) ends the file */
        uint32_t io_lo = le32(hd + 16), io_hi = le32(hd + 20), isz = le32(hd + 24);
        int64_t fsz = fs->size(fs->ctx, epc_path);
        if (io_hi != 0 || io_lo < sizeof hd || isz > EPC_MAX_INDEX || fsz < 0 ||
            (int64_t)io_lo + (int64_t)isz != fsz)
            goto done;
        if (!skip_bytes(fs, h, io_lo - sizeof hd)) goto done;
        uint8_t *tail = malloc(isz ? isz : 1);
        if (!tail) { result = BB_ERR_NOMEM; goto done; }
        if (read_full(fs, h, tail, isz)) {
            /* the title is stored as u16 length + bytes */
            for (size_t i = 0; i + 2 + tl <= isz; i++) {
                if (tail[i] == (uint8_t)(tl & 0xFF) && tail[i + 1] == (uint8_t)(tl >> 8) &&
                    memcmp(tail + i + 2, title, tl) == 0) {
                    *pages = np;
                    if (version_out) *version_out = version;
                    result = BB_OK;
                    break;
                }
            }
        }
        free(tail);
    } else {
        /* older formats: u16 title length at 6 and the title right after the 32-byte header */
        if (le16(hd + 6) != tl) goto done;
        char t[201];
        if (!read_full(fs, h, t, tl) || memcmp(t, title, tl) != 0) goto done;
        *pages = np;
        if (version_out) *version_out = version;
        result = BB_OK;
    }
done:
    fs->close(fs->ctx, h);
    return result;
}

bb_status bb_dsl_epc_starts(bb_fs *fs, const char *epc_path, uint32_t **starts, uint32_t *pages)
{
    if (!fs || !epc_path || !starts || !pages) return BB_ERR_INVALID_ARG;
    void *h = NULL;
    if (fs->open_read(fs->ctx, epc_path, &h) != BB_OK) return BB_ERR_IO;
    bb_status result = BB_ERR_NOT_FOUND;
    uint8_t hd[32];
    uint8_t *ix = NULL;
    uint32_t *st = NULL;
    if (!read_full(fs, h, hd, sizeof hd) || memcmp(hd, "GCPE", 4) != 0 || le16(hd + 4) != 25) goto done;
    uint32_t np = le32(hd + 8), io_lo = le32(hd + 16), io_hi = le32(hd + 20), isz = le32(hd + 24);
    int64_t fsz = fs->size(fs->ctx, epc_path);
    /* the index starts with one 22-byte record per page: text ref (u32 block, u32 offset, u16 words), search ref, u16 links */
    if (np == 0 || np > EPC_MAX_PAGES || io_hi != 0 || io_lo < sizeof hd || isz > EPC_MAX_INDEX || fsz < 0 ||
        (int64_t)io_lo + (int64_t)isz != fsz || (uint64_t)np * 22 > isz)
        goto done;
    if (!skip_bytes(fs, h, io_lo - sizeof hd)) goto done;
    size_t need = (size_t)np * 22;
    ix = malloc(need);
    st = malloc(((size_t)np + 1) * sizeof *st);
    if (!ix || !st) { result = BB_ERR_NOMEM; goto done; }
    if (!read_full(fs, h, ix, need)) goto done;
    uint32_t acc = 0;
    for (uint32_t p = 0; p < np; p++) {
        st[p] = acc;
        acc += le16(ix + (size_t)p * 22 + 8);
    }
    st[np] = acc;
    if (acc == 0) goto done;
    *starts = st;
    *pages = np;
    st = NULL;
    result = BB_OK;
done:
    free(ix);
    free(st);
    fs->close(fs->ctx, h);
    return result;
}

uint32_t bb_progress_to_page_w(double percent, const uint32_t *starts, uint32_t pages)
{
    if (!starts || pages == 0) return 1;
    if (percent < 0) percent = 0;
    if (percent > 1) percent = 1;
    double target = percent * (double)starts[pages] + 0.5; /* half a word: float rounding must not drop us a page */
    uint32_t lo = 0, hi = pages - 1; /* the last page that starts at or before the target */
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo + 1) / 2;
        if ((double)starts[mid] <= target) lo = mid;
        else hi = mid - 1;
    }
    return lo + 1;
}

double bb_progress_from_page_w(uint32_t page, const uint32_t *starts, uint32_t pages)
{
    if (!starts || pages == 0 || starts[pages] == 0) return 0.0;
    if (page < 1) page = 1;
    if (page > pages) page = pages;
    return (double)starts[page - 1] / (double)starts[pages];
}

/* ------------------------------------------------------------------ manifest */

static const char *base_of(const char *p, size_t n, size_t *bl)
{
    size_t s = 0;
    for (size_t i = 0; i < n; i++)
        if (p[i] == '/') s = i + 1;
    *bl = n - s;
    return p + s;
}

bb_status bb_dsl_manifest_title(const char *manifest, size_t len, const char *book_path, char *title,
                                size_t title_size)
{
    if (!manifest || !book_path || !title || title_size == 0) return BB_ERR_INVALID_ARG;
    size_t bp_len = strlen(book_path), want_len;
    const char *want = base_of(book_path, bp_len, &want_len);
    size_t pos = 0;
    while (pos < len) {
        size_t eol = pos;
        while (eol < len && manifest[eol] != '\n') eol++;
        size_t end = eol;
        if (end > pos && manifest[end - 1] == '\r') end--;
        /* cover <TAB> title <TAB> path */
        size_t t1 = NPOS, t2 = NPOS;
        for (size_t i = pos; i < end; i++) {
            if (manifest[i] != '\t') continue;
            if (t1 == NPOS) t1 = i;
            else { t2 = i; break; }
        }
        if (t1 != NPOS && t2 != NPOS) {
            size_t pl = end - (t2 + 1), bl;
            const char *p = manifest + t2 + 1;
            const char *b = base_of(p, pl, &bl);
            if ((pl == bp_len && memcmp(p, book_path, pl) == 0) || (bl == want_len && memcmp(b, want, bl) == 0)) {
                size_t tl = t2 - (t1 + 1);
                if (tl == 0 || tl >= title_size) return BB_ERR_NOT_FOUND;
                memcpy(title, manifest + t1 + 1, tl);
                title[tl] = '\0';
                return BB_OK;
            }
        }
        pos = eol + 1;
    }
    return BB_ERR_NOT_FOUND;
}

/* ------------------------------------------------------------------ 3dslibris.xml */

static size_t xml_unesc(const char *s, size_t n, char *out, size_t cap)
{
    static const struct { const char *ent; char ch; } map[] = {
        {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < cap;) {
        bool hit = false;
        if (s[i] == '&') {
            for (size_t m = 0; m < sizeof map / sizeof map[0]; m++) {
                size_t el = strlen(map[m].ent);
                if (i + el <= n && memcmp(s + i, map[m].ent, el) == 0) {
                    out[o++] = map[m].ch;
                    i += el;
                    hit = true;
                    break;
                }
            }
        }
        if (!hit) out[o++] = s[i++];
    }
    out[o] = '\0';
    return o;
}

static size_t xml_esc(const char *s, char *out, size_t cap)
{
    size_t o = 0;
    for (; *s && o + 7 < cap; s++) {
        const char *rep = NULL;
        switch (*s) {
        case '&': rep = "&amp;"; break;
        case '<': rep = "&lt;"; break;
        case '>': rep = "&gt;"; break;
        case '"': rep = "&quot;"; break;
        case '\'': rep = "&apos;"; break;
        default: break;
        }
        if (rep) { size_t l = strlen(rep); memcpy(out + o, rep, l); o += l; }
        else out[o++] = *s;
    }
    out[o] = '\0';
    return o;
}

/* Value of name="..." inside the tag [tag, tag+tl): unescaped into out; a and b are the value's byte range. */
static bool attr_get(const char *tag, size_t tl, const char *name, char *out, size_t cap, size_t *a, size_t *b)
{
    char pat[32];
    int pl = snprintf(pat, sizeof pat, " %s=\"", name);
    size_t i = find_at(tag, tl, 0, pat);
    if (i == NPOS) return false;
    size_t s = i + (size_t)pl, e = s;
    while (e < tl && tag[e] != '"') e++;
    if (e >= tl) return false;
    xml_unesc(tag + s, e - s, out, cap);
    *a = s;
    *b = e;
    return true;
}

/* Next "<book " tag at or after *pos: *pos = index of '<', *end = index of its '>'. */
static bool next_book(const char *xml, size_t len, size_t *pos, size_t *end)
{
    size_t i = find_at(xml, len, *pos, "<book ");
    if (i == NPOS) return false;
    size_t e = i;
    while (e < len && xml[e] != '>') e++;
    if (e >= len) return false;
    *pos = i;
    *end = e;
    return true;
}

static bool book_matches(const char *xml, size_t i, size_t e, const char *file, const char *folder)
{
    char f[XML_FIELD_MAX * 2], d[XML_FIELD_MAX * 2];
    size_t a, b;
    if (!attr_get(xml + i, e - i, "file", f, sizeof f, &a, &b)) return false;
    if (!attr_get(xml + i, e - i, "folder", d, sizeof d, &a, &b)) return false;
    return strcmp(f, file) == 0 && strcmp(d, folder) == 0;
}

bb_status bb_dsl_xml_get_page(const char *xml, size_t len, const char *file, const char *folder, uint32_t *page)
{
    if (!xml || !file || !folder || !page) return BB_ERR_INVALID_ARG;
    size_t pos = 0, e;
    while (next_book(xml, len, &pos, &e)) {
        if (book_matches(xml, pos, e, file, folder)) {
            char v[16];
            size_t a, b;
            *page = attr_get(xml + pos, e - pos, "page", v, sizeof v, &a, &b) ? (uint32_t)strtoul(v, NULL, 10) : 0;
            return BB_OK;
        }
        pos = e;
    }
    return BB_ERR_NOT_FOUND;
}

bb_status bb_dsl_xml_set_page(const char *xml, size_t len, const char *file, const char *folder, uint32_t page,
                              char **out, size_t *out_len)
{
    if (!xml || !file || !folder || !out || !out_len || page == 0) return BB_ERR_INVALID_ARG;
    if (strlen(file) > XML_FIELD_MAX || strlen(folder) > XML_FIELD_MAX) return BB_ERR_TOO_BIG;
    char *buf = malloc(len + 4096);
    if (!buf) return BB_ERR_NOMEM;
    char pg[16];
    snprintf(pg, sizeof pg, "%u", (unsigned)page);
    size_t pos = 0, e, o = 0;
    while (next_book(xml, len, &pos, &e)) {
        if (book_matches(xml, pos, e, file, folder)) {
            char v[16];
            size_t a, b;
            if (attr_get(xml + pos, e - pos, "page", v, sizeof v, &a, &b)) { /* replace the number */
                size_t vs = pos + a, ve = pos + b;
                memcpy(buf, xml, vs);
                o = vs;
                o += (size_t)snprintf(buf + o, 16, "%s", pg);
                memcpy(buf + o, xml + ve, len - ve);
                o += len - ve;
            } else { /* add the attribute before the closing > (or />) */
                size_t ins = e;
                if (ins > pos && xml[ins - 1] == '/') ins--;
                memcpy(buf, xml, ins);
                o = ins;
                o += (size_t)snprintf(buf + o, 32, " page=\"%s\"", pg);
                memcpy(buf + o, xml + ins, len - ins);
                o += len - ins;
            }
            buf[o] = '\0';
            *out = buf;
            *out_len = o;
            return BB_OK;
        }
        pos = e;
    }
    /* no entry yet: add one before </books> */
    size_t end = find_at(xml, len, 0, "</books>");
    if (end == NPOS) { free(buf); return BB_ERR_PARSE; }
    char ef[XML_FIELD_MAX * 6 + 8], ed[XML_FIELD_MAX * 6 + 8];
    xml_esc(file, ef, sizeof ef);
    xml_esc(folder, ed, sizeof ed);
    memcpy(buf, xml, end);
    o = end;
    o += (size_t)snprintf(buf + o, 4000, "\t<book file=\"%s\" folder=\"%s\" page=\"%s\">\n\t\t</book>\n\t", ef, ed, pg);
    memcpy(buf + o, xml + end, len - end);
    o += len - end;
    buf[o] = '\0';
    *out = buf;
    *out_len = o;
    return BB_OK;
}

/* ------------------------------------------------------------------ file helpers */

bb_status bb_progress_read_file(bb_fs *fs, const char *path, size_t max_bytes, char **data, size_t *len)
{
    if (!fs || !path || !data || !len) return BB_ERR_INVALID_ARG;
    int64_t sz = fs->size(fs->ctx, path);
    if (sz < 0) return BB_ERR_NOT_FOUND;
    if ((uint64_t)sz > max_bytes) return BB_ERR_TOO_BIG;
    void *h = NULL;
    if (fs->open_read(fs->ctx, path, &h) != BB_OK) return BB_ERR_IO;
    char *buf = malloc((size_t)sz + 1);
    bb_status r = buf ? BB_OK : BB_ERR_NOMEM;
    if (buf && !read_full(fs, h, buf, (size_t)sz)) r = BB_ERR_IO;
    fs->close(fs->ctx, h);
    if (r != BB_OK) { free(buf); return r; }
    buf[sz] = '\0';
    *data = buf;
    *len = (size_t)sz;
    return BB_OK;
}

bb_status bb_progress_write_file(bb_fs *fs, const char *path, const char *data, size_t len)
{
    if (!fs || !path || !data) return BB_ERR_INVALID_ARG;
    char tmp[BB_PATH_MAX_LEN + 8];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return BB_ERR_TOO_BIG;
    void *h = NULL;
    bb_status r = fs->open_write(fs->ctx, tmp, false, &h);
    if (r != BB_OK) return r;
    r = len ? fs->write(fs->ctx, h, data, len) : BB_OK;
    fs->close(fs->ctx, h);
    if (r != BB_OK) { fs->remove(fs->ctx, tmp); return r; }
    if (fs->exists(fs->ctx, path)) fs->remove(fs->ctx, path);
    r = fs->rename(fs->ctx, tmp, path);
    if (r != BB_OK) fs->remove(fs->ctx, tmp);
    return r;
}
