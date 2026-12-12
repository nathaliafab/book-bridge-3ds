/* SPDX-License-Identifier: LicenseRef-TBD */
#include "meta.h"

#include <3ds.h>
#include <citro2d.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "busy.h"
#include "cover.h"
#include "epub_meta.h"
#include "ui.h"
#include "url.h"

#define CACHE_N 12
#define TEX_SIDE 128
#define DEBOUNCE_MS 450
#define WIN_SZ 16384
#define KEY_SZ 1100

typedef struct entry {
    char key[KEY_SZ];
    bool used, failed;
    ui_meta m;
    bool has_tex;
    C3D_Tex tex;
    Tex3DS_SubTexture sub;
    u64 touched;
} entry;

static entry g_cache[CACHE_N];

typedef struct job {
    char key[KEY_SZ];
    char path[BB_PATH_MAX_LEN + 1];
    int64_t size;
    bool remote;
    bb_api *api;
    volatile bool cancel;
    bb_status r;
    bb_epub_meta meta;
    uint8_t *rgba;
    int w, h;
} job;

static job g_job;
static bb_worker *g_worker;

static char g_cur_key[KEY_SZ];
static char g_cur_path[BB_PATH_MAX_LEN + 1];
static int64_t g_cur_size;
static bool g_cur_remote;
static u64 g_cur_since;

typedef struct local_src {
    FILE *f;
} local_src;

static bb_status local_read(void *ctx, int64_t off, void *dst, size_t len)
{
    local_src *l = ctx;
    if (fseek(l->f, (long)off, SEEK_SET) != 0) return BB_ERR_IO;
    return fread(dst, 1, len, l->f) == len ? BB_OK : BB_ERR_IO;
}

typedef struct remote_src {
    bb_api *api;
    const char *path;
    int64_t size, from;
    volatile bool *cancel;
    uint8_t win[WIN_SZ];
    int64_t win_off;
    size_t win_len;
    uint8_t *dst;
    size_t cap, got;
    bool bad;
} remote_src;

static size_t remote_sink(const void *data, size_t n, void *ctx)
{
    remote_src *r = ctx;
    if (*r->cancel) return 0;
    size_t room = r->cap - r->got, take = n < room ? n : room;
    memcpy(r->dst + r->got, data, take);
    r->got += take;
    return r->got == r->cap ? 0 : n; /* returning short stops the download once we have enough */
}

static bool remote_status(int status, int64_t len, void *ctx)
{
    remote_src *r = ctx;
    (void)len;
    r->bad = !(status == 206 || (status == 200 && r->from == 0));
    return !r->bad;
}

static bb_status remote_fetch(remote_src *r, int64_t from, void *dst, size_t cap)
{
    r->from = from;
    r->dst = dst;
    r->cap = cap;
    r->got = 0;
    r->bad = false;
    bb_download_sink sink = {remote_sink, remote_status, NULL, r};
    bb_status st = bb_api_download(r->api, r->path, from, &sink);
    if (r->got == cap) return BB_OK;
    return st != BB_OK ? st : BB_ERR_IO;
}

static bb_status remote_read(void *ctx, int64_t off, void *dst, size_t len)
{
    remote_src *r = ctx;
    if (off < 0 || len == 0 || off + (int64_t)len > r->size) return BB_ERR_PARSE;
    if (r->win_len && off >= r->win_off && off + (int64_t)len <= r->win_off + (int64_t)r->win_len) {
        memcpy(dst, r->win + (off - r->win_off), len);
        return BB_OK;
    }
    if (len >= WIN_SZ) return remote_fetch(r, off, dst, len);
    int64_t left = r->size - off;
    size_t want = left < WIN_SZ ? (size_t)left : WIN_SZ;
    r->win_len = 0;
    bb_status st = remote_fetch(r, off, r->win, want);
    if (st != BB_OK) return st;
    r->win_off = off;
    r->win_len = want;
    memcpy(dst, r->win, len);
    return BB_OK;
}

static void job_main(void *arg)
{
    job *j = arg;
    bb_epub_src src = {NULL, j->size, NULL, &j->cancel};
    local_src ls = {NULL};
    remote_src *rs = NULL;
    if (j->remote) {
        rs = calloc(1, sizeof *rs);
        if (!rs) {
            j->r = BB_ERR_NOMEM;
            return;
        }
        rs->api = j->api;
        rs->path = j->path;
        rs->size = j->size;
        rs->cancel = &j->cancel;
        src.read = remote_read;
        src.ctx = rs;
    } else {
        ls.f = fopen(j->path, "rb");
        if (!ls.f) {
            j->r = BB_ERR_IO;
            return;
        }
        src.read = local_read;
        src.ctx = &ls;
    }
    j->r = bb_epub_read_meta(&src, true, &j->meta);
    if (j->r == BB_OK && j->meta.cover) {
        if (bb_cover_decode(j->meta.cover, j->meta.cover_len, TEX_SIDE, TEX_SIDE, &j->rgba, &j->w, &j->h) != BB_OK)
            j->rgba = NULL;
        free(j->meta.cover);
        j->meta.cover = NULL;
    }
    if (ls.f) fclose(ls.f);
    free(rs);
}

static void entry_free(entry *e)
{
    if (e->has_tex) C3D_TexDelete(&e->tex);
    memset(e, 0, sizeof *e);
}

static entry *entry_find(const char *key)
{
    for (int i = 0; i < CACHE_N; i++)
        if (g_cache[i].used && strcmp(g_cache[i].key, key) == 0) return &g_cache[i];
    return NULL;
}

static entry *entry_slot(void)
{
    entry *old = &g_cache[0];
    for (int i = 0; i < CACHE_N; i++) {
        if (!g_cache[i].used) return &g_cache[i];
        if (g_cache[i].touched < old->touched) old = &g_cache[i];
    }
    entry_free(old);
    return old;
}

static unsigned morton8(unsigned x, unsigned y)
{
    return (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
}

#define CORNER_R 4.0f

/* Alpha 0..255 for a pixel of a w x h image with rounded corners (soft edge). */
static unsigned corner_alpha(int x, int y, int w, int h)
{
    float px = (float)x + 0.5f, py = (float)y + 0.5f;
    float cx = px < CORNER_R ? CORNER_R : (px > (float)w - CORNER_R ? (float)w - CORNER_R : px);
    float cy = py < CORNER_R ? CORNER_R : (py > (float)h - CORNER_R ? (float)h - CORNER_R : py);
    float d = sqrtf((px - cx) * (px - cx) + (py - cy) * (py - cy)), a = CORNER_R + 0.5f - d;
    return a >= 1.0f ? 255u : (a <= 0.0f ? 0u : (unsigned)(a * 255.0f));
}

static bool make_texture(entry *e, const uint8_t *rgba, int w, int h)
{
    if (!C3D_TexInit(&e->tex, TEX_SIDE, TEX_SIDE, GPU_RGBA8)) return false;
    u32 *dst = e->tex.data;
    memset(dst, 0, (size_t)TEX_SIDE * TEX_SIDE * 4);
    for (int y = 0; y < h; y++) {
        unsigned ty = (unsigned)(TEX_SIDE - h + y);
        for (int x = 0; x < w; x++) {
            const uint8_t *p = rgba + ((size_t)y * (size_t)w + (size_t)x) * 4;
            u32 px = ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | corner_alpha(x, y, w, h);
            unsigned tile = (ty >> 3) * (TEX_SIDE >> 3) + ((unsigned)x >> 3);
            dst[tile * 64 + morton8((unsigned)x & 7, ty & 7)] = px;
        }
    }
    GSPGPU_FlushDataCache(e->tex.data, e->tex.size);
    C3D_TexSetFilter(&e->tex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&e->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    e->sub.width = (u16)w;
    e->sub.height = (u16)h;
    e->sub.left = 0.0f;
    e->sub.top = 1.0f;
    e->sub.right = (float)w / TEX_SIDE;
    e->sub.bottom = 1.0f - (float)h / TEX_SIDE;
    e->has_tex = true;
    return true;
}

static void job_finish(bool keep)
{
    bb_worker_join(g_worker);
    g_worker = NULL;
    if (keep && g_job.r != BB_ERR_CANCELLED) {
        entry *e = entry_find(g_job.key);
        if (!e) e = entry_slot();
        entry_free(e);
        snprintf(e->key, sizeof e->key, "%s", g_job.key);
        e->used = true;
        e->touched = osGetTime();
        if (g_job.r == BB_OK) {
            snprintf(e->m.title, sizeof e->m.title, "%s", g_job.meta.title);
            snprintf(e->m.author, sizeof e->m.author, "%s", g_job.meta.author);
            e->m.has_cover = g_job.rgba && make_texture(e, g_job.rgba, g_job.w, g_job.h);
        } else {
            e->failed = true;
        }
    }
    free(g_job.rgba);
    free(g_job.meta.cover);
    g_job.rgba = NULL;
    g_job.meta.cover = NULL;
}

static void key_of(char *out, size_t n, bool remote, const char *path, int64_t size)
{
    snprintf(out, n, "%c:%s:%lld", remote ? 'k' : 'l', path, (long long)size);
}

const ui_meta *ui_meta_track(bb_api *api, const char *path, int64_t size, bool remote, bool net_ok)
{
    if (g_worker && bb_worker_done(g_worker)) job_finish(true);
    if (!path) {
        g_cur_key[0] = '\0';
        return NULL;
    }
    char key[KEY_SZ];
    key_of(key, sizeof key, remote, path, size);
    if (strcmp(key, g_cur_key) != 0) {
        snprintf(g_cur_key, sizeof g_cur_key, "%s", key);
        snprintf(g_cur_path, sizeof g_cur_path, "%s", path);
        g_cur_size = size;
        g_cur_remote = remote;
        g_cur_since = osGetTime();
        if (g_worker && g_job.remote && strcmp(g_job.key, key) != 0) g_job.cancel = true;
    }
    entry *e = entry_find(key);
    if (e) {
        e->touched = osGetTime();
        return e->failed ? NULL : &e->m;
    }
    if (!g_worker && osGetTime() - g_cur_since >= DEBOUNCE_MS && (!remote || net_ok)) {
        memset(&g_job, 0, sizeof g_job);
        snprintf(g_job.key, sizeof g_job.key, "%s", g_cur_key);
        snprintf(g_job.path, sizeof g_job.path, "%s", g_cur_path);
        g_job.size = g_cur_size;
        g_job.remote = g_cur_remote;
        g_job.api = api;
        g_worker = bb_worker_start(job_main, &g_job);
    }
    return NULL;
}

void ui_meta_draw_cover(const ui_meta *m, float x, float y, float w, float h)
{
    if (!m || !m->has_cover) return;
    const entry *e = (const entry *)((const char *)m - offsetof(entry, m));
    float s = w / e->sub.width < h / e->sub.height ? w / e->sub.width : h / e->sub.height;
    float dw = e->sub.width * s, dh = e->sub.height * s;
    float dx = x + (w - dw) / 2, dy = y + (h - dh) / 2;
    ui_cover_image(&e->tex, &e->sub, dx, dy, dw, dh);
}

void ui_meta_quiesce(void)
{
    if (!g_worker) return;
    g_job.cancel = true;
    job_finish(false);
}

void ui_meta_clear(void)
{
    ui_meta_quiesce();
    for (int i = 0; i < CACHE_N; i++) entry_free(&g_cache[i]);
    g_cur_key[0] = '\0';
}
