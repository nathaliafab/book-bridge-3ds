/* Test doubles: a scriptable HTTP transport and an in-memory filesystem. */
#ifndef BB_FAKES_H
#define BB_FAKES_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "fs.h"
#include "http_transport.h"

/* ---------- fake HTTP ---------- */

typedef struct fake_http fake_http;
typedef bb_http_result (*fake_handler)(fake_http *fh, const bb_http_request *req);

struct fake_http {
    bb_http_transport t; /* must stay first */
    fake_handler handler;
    void *user;
    int calls;
    int clear_cookie_calls;
    /* last request */
    char method[16], url[2048], bearer[300], ctype[80];
    char headers[4][320];
    size_t n_headers;
    int64_t range_from;
    bool use_cookies;
    int body_requests_with_secret; /* requests whose body contained fh->secret */
    const char *secret;
    char last_body[2048];
};

static bb_http_result fake_perform(bb_http_transport *self, const bb_http_request *req)
{
    fake_http *fh = (fake_http *)self;
    fh->calls++;
    snprintf(fh->method, sizeof fh->method, "%s", req->method ? req->method : "");
    snprintf(fh->url, sizeof fh->url, "%s", req->url ? req->url : "");
    snprintf(fh->bearer, sizeof fh->bearer, "%s", req->bearer ? req->bearer : "");
    snprintf(fh->ctype, sizeof fh->ctype, "%s", req->content_type ? req->content_type : "");
    fh->n_headers = req->n_headers > 4 ? 4 : req->n_headers;
    for (size_t i = 0; i < fh->n_headers; i++)
        snprintf(fh->headers[i], sizeof fh->headers[i], "%s", req->headers[i]);
    fh->range_from = req->range_from;
    fh->use_cookies = req->use_cookies;
    fh->last_body[0] = '\0';
    if (req->body && req->body_size < sizeof fh->last_body) {
        memcpy(fh->last_body, req->body, req->body_size);
        fh->last_body[req->body_size] = '\0';
        if (fh->secret && strstr(fh->last_body, fh->secret)) fh->body_requests_with_secret++;
    }
    return fh->handler(fh, req);
}

static void fake_clear_cookies(bb_http_transport *self)
{
    ((fake_http *)self)->clear_cookie_calls++;
}

static void fake_init(fake_http *fh, fake_handler h)
{
    memset(fh, 0, sizeof *fh);
    fh->t.perform = fake_perform;
    fh->t.clear_cookies = fake_clear_cookies;
    fh->handler = h;
}

static inline int fake_has_header(const fake_http *fh, const char *line)
{
    for (size_t i = 0; i < fh->n_headers; i++)
        if (strcmp(fh->headers[i], line) == 0) return 1;
    return 0;
}

/* Sends a canned response through the same callbacks a real transport would use. */
static bb_http_result fake_reply(const bb_http_request *req, int status, const void *body,
                                 size_t len, size_t chunk)
{
    bb_http_result r = {status, false, false};
    if (req->on_status && !req->on_status(status, (int64_t)len, req->on_status_ctx)) {
        r.aborted_by_callback = true;
        return r;
    }
    size_t off = 0;
    while (off < len) {
        size_t n = len - off < chunk ? len - off : chunk;
        if (req->sink && req->sink((const uint8_t *)body + off, n, req->sink_ctx) != n) {
            r.aborted_by_callback = true;
            return r;
        }
        off += n;
        if (req->progress && !req->progress((int64_t)off, (int64_t)len, req->progress_ctx)) {
            r.aborted_by_callback = true;
            return r;
        }
    }
    return r;
}

static inline bb_http_result fake_neterr(void)
{
    bb_http_result r = {0, true, false};
    return r;
}

/* ---------- in-memory filesystem ---------- */

typedef struct mfile {
    char path[320];
    uint8_t *data;
    size_t len;
    bool used;
} mfile;

typedef struct memfs {
    mfile f[16];
    int64_t free_bytes;
    int open_handles;
} memfs;

typedef struct mhandle {
    mfile *file;
    size_t pos;
} mhandle;

static mfile *mem_find(memfs *m, const char *path)
{
    for (int i = 0; i < 16; i++)
        if (m->f[i].used && strcmp(m->f[i].path, path) == 0) return &m->f[i];
    return NULL;
}

static mfile *mem_create(memfs *m, const char *path)
{
    mfile *f = mem_find(m, path);
    if (f) { free(f->data); f->data = NULL; f->len = 0; return f; }
    for (int i = 0; i < 16; i++) {
        if (!m->f[i].used) {
            m->f[i].used = true;
            snprintf(m->f[i].path, sizeof m->f[i].path, "%s", path);
            m->f[i].data = NULL;
            m->f[i].len = 0;
            return &m->f[i];
        }
    }
    return NULL;
}

static void mem_put(memfs *m, const char *path, const void *data, size_t len)
{
    mfile *f = mem_create(m, path);
    f->data = malloc(len ? len : 1);
    memcpy(f->data, data, len);
    f->len = len;
}

static void mem_free_all(memfs *m)
{
    for (int i = 0; i < 16; i++) { free(m->f[i].data); m->f[i].data = NULL; m->f[i].used = false; }
}

static bool m_exists(void *c, const char *p) { return mem_find(c, p) != NULL; }
static int64_t m_size(void *c, const char *p) { mfile *f = mem_find(c, p); return f ? (int64_t)f->len : -1; }
static int64_t m_free(void *c, const char *d) { (void)d; return ((memfs *)c)->free_bytes; }

static bb_status m_open_write(void *c, const char *p, bool append, void **h)
{
    memfs *m = c;
    mfile *f = append ? mem_find(m, p) : mem_create(m, p);
    if (!f) f = mem_create(m, p);
    if (!f) return BB_ERR_IO;
    mhandle *mh = malloc(sizeof *mh);
    mh->file = f;
    mh->pos = f->len;
    m->open_handles++;
    *h = mh;
    return BB_OK;
}

static bb_status m_write(void *c, void *h, const void *d, size_t n)
{
    (void)c;
    mhandle *mh = h;
    uint8_t *p = realloc(mh->file->data, mh->file->len + n + 1);
    if (!p) return BB_ERR_IO;
    mh->file->data = p;
    memcpy(p + mh->file->len, d, n);
    mh->file->len += n;
    return BB_OK;
}

static bb_status m_open_read(void *c, const char *p, void **h)
{
    memfs *m = c;
    mfile *f = mem_find(m, p);
    if (!f) return BB_ERR_IO;
    mhandle *mh = malloc(sizeof *mh);
    mh->file = f;
    mh->pos = 0;
    m->open_handles++;
    *h = mh;
    return BB_OK;
}

static bb_status m_read(void *c, void *h, void *dst, size_t cap, size_t *got)
{
    (void)c;
    mhandle *mh = h;
    size_t n = mh->file->len - mh->pos;
    if (n > cap) n = cap;
    memcpy(dst, mh->file->data + mh->pos, n);
    mh->pos += n;
    *got = n;
    return BB_OK;
}

static void m_close(void *c, void *h)
{
    ((memfs *)c)->open_handles--;
    free(h);
}

static bb_status m_rename(void *c, const char *from, const char *to)
{
    memfs *m = c;
    mfile *f = mem_find(m, from);
    if (!f) return BB_ERR_IO;
    mfile *old = mem_find(m, to);
    if (old) { free(old->data); old->used = false; old->data = NULL; }
    snprintf(f->path, sizeof f->path, "%s", to);
    return BB_OK;
}

static bb_status m_remove(void *c, const char *p)
{
    mfile *f = mem_find(c, p);
    if (!f) return BB_ERR_IO;
    free(f->data);
    f->data = NULL;
    f->used = false;
    return BB_OK;
}

static bb_fs memfs_as_fs(memfs *m)
{
    bb_fs fs = {m, m_exists, m_size, m_free, m_open_write, m_write, m_open_read, m_read, m_close,
                m_rename, m_remove};
    return fs;
}

#endif
