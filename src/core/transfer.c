/* SPDX-License-Identifier: LicenseRef-TBD */
#include "transfer.h"

#include <stdio.h>
#include <string.h>

#include "sha256.h"

#define BB_DIR_PATH_MAX 320

void bb_transfer_opts_default(bb_transfer_opts *o)
{
    o->name_max = BB_FILENAME_MAX_DEFAULT;
    o->free_margin = 1024 * 1024;
    o->require_checksum = true;
}

typedef struct dl_state {
    bb_fs *fs;
    void *handle;
    const char *part_path;
    int64_t offset;        /* bytes already in the .part file */
    int64_t total;         /* expected final size, or -1      */
    bool want_resume;
    bb_status err;         /* first local error                */
    bool user_cancelled;   /* the cancelled() hook fired       */
    const bb_transfer_hooks *hooks;
} dl_state;

static bool on_status(int status, int64_t content_length, void *ctx)
{
    dl_state *s = ctx;
    (void)content_length;
    if (status == 206 && s->want_resume) return true; /* append to the existing data */
    if (status == 200) {
        /* Full body: either a fresh download or the server ignored our Range. */
        if (s->want_resume) {
            s->fs->close(s->fs->ctx, s->handle);
            s->handle = NULL;
            if (s->fs->open_write(s->fs->ctx, s->part_path, false, &s->handle) != BB_OK) {
                s->err = BB_ERR_IO;
                return false;
            }
            s->offset = 0;
            s->want_resume = false;
        }
        return true;
    }
    return false; /* anything else: do not write the error body into the book file */
}

/* Called by the transport about once a second even when no data arrives, so a stalled download can be cancelled. */
static bool on_progress(int64_t done, int64_t total, void *ctx)
{
    dl_state *s = ctx;
    (void)done;
    (void)total;
    if (s->hooks && s->hooks->cancelled && s->hooks->cancelled(s->hooks->ctx)) {
        s->user_cancelled = true;
        return false;
    }
    return true;
}

static size_t on_write(const void *data, size_t len, void *ctx)
{
    dl_state *s = ctx;
    if (s->hooks && s->hooks->cancelled && s->hooks->cancelled(s->hooks->ctx)) {
        s->user_cancelled = true;
        return 0;
    }
    if (s->total >= 0 && s->offset + (int64_t)len > s->total) { /* longer than the listing said: stop, do not fill the card */
        s->err = BB_ERR_INTEGRITY;
        return 0;
    }
    if (s->fs->write(s->fs->ctx, s->handle, data, len) != BB_OK) {
        s->err = BB_ERR_IO;
        return 0;
    }
    s->offset += (int64_t)len;
    if (s->hooks && s->hooks->progress) s->hooks->progress(s->offset, s->total, s->hooks->ctx);
    return len;
}

typedef struct exists_ctx { bb_fs *fs; const char *dir; } exists_ctx;

static bool name_exists(const char *name, void *c)
{
    exists_ctx *e = c;
    char p[BB_DIR_PATH_MAX];
    if (snprintf(p, sizeof p, "%s/%s", e->dir, name) >= (int)sizeof p) return true;
    return e->fs->exists(e->fs->ctx, p);
}

bb_status bb_transfer_hash_file(bb_fs *fs, const char *path, char hex[BB_SHA256_HEX_LEN])
{
    void *h = NULL;
    bb_status r = fs->open_read(fs->ctx, path, &h);
    if (r != BB_OK) return r;
    bb_sha256 c;
    bb_sha256_init(&c);
    uint8_t buf[4096];
    for (;;) {
        size_t got = 0;
        r = fs->read(fs->ctx, h, buf, sizeof buf, &got);
        if (r != BB_OK) break;
        if (got == 0) break;
        bb_sha256_update(&c, buf, got);
    }
    fs->close(fs->ctx, h);
    if (r != BB_OK) return r;
    uint8_t d[BB_SHA256_DIGEST_LEN];
    bb_sha256_final(&c, d);
    bb_sha256_to_hex(d, hex);
    return BB_OK;
}

bb_status bb_transfer_download(bb_api *api, bb_fs *fs, const char *remote_path,
                               int64_t expected_size, const char *dest_dir, const char *server_name,
                               const bb_transfer_opts *opts, const bb_transfer_hooks *hooks,
                               char *final_path, size_t final_path_size)
{
    if (!api || !fs || !remote_path || !dest_dir || !server_name || !final_path)
        return BB_ERR_INVALID_ARG;
    bb_transfer_opts def;
    if (!opts) { bb_transfer_opts_default(&def); opts = &def; }

    /* 1. name: sanitise, allow-list the extension, never overwrite */
    char name[BB_FILENAME_MAX_DEFAULT * 2 + 8];
    if (opts->name_max > BB_FILENAME_MAX_DEFAULT * 2) return BB_ERR_INVALID_ARG;
    bb_status r = bb_filename_sanitize(server_name, opts->name_max, name, sizeof name);
    if (r != BB_OK) return r;
    if (!bb_filename_ext_allowed(name)) return BB_ERR_POLICY;
    exists_ctx ec = {fs, dest_dir};
    r = bb_filename_make_unique(name, sizeof name, opts->name_max, name_exists, &ec);
    if (r != BB_OK) return r;

    char final_p[BB_DIR_PATH_MAX], part_p[BB_DIR_PATH_MAX + 8];
    if (snprintf(final_p, sizeof final_p, "%s/%s", dest_dir, name) >= (int)sizeof final_p)
        return BB_ERR_TOO_BIG;
    snprintf(part_p, sizeof part_p, "%s.part", final_p);
    if (strlen(final_p) >= final_path_size) return BB_ERR_TOO_BIG;

    /* 2. resume point and free-space check */
    int64_t have = fs->size(fs->ctx, part_p);
    bool have_part = have >= 0;
    if (!have_part) have = 0;
    if (expected_size >= 0 && have > expected_size) {
        (void)fs->remove(fs->ctx, part_p);
        have = 0;
        have_part = false;
    }
    if (expected_size >= 0) {
        int64_t freeb = fs->free_space(fs->ctx, dest_dir);
        if (freeb < 0) return BB_ERR_IO;
        if (freeb < (expected_size - have) + opts->free_margin) return BB_ERR_NO_SPACE;
    }

    /* 3. download (skipped when the .part file is already complete) */
    if (!(expected_size >= 0 && have_part && have == expected_size)) { /* an empty book still needs its GET */
        dl_state st = {fs, NULL, part_p, have, expected_size, have > 0, BB_OK, false, hooks};
        r = fs->open_write(fs->ctx, part_p, have > 0, &st.handle);
        if (r != BB_OK) return r;
        bb_download_sink sink = {on_write, on_status, on_progress, &st};
        r = bb_api_download(api, remote_path, have > 0 ? have : -1, &sink);
        if (st.handle) fs->close(fs->ctx, st.handle);
        if (st.err != BB_OK) {
            if (st.err == BB_ERR_INTEGRITY) (void)fs->remove(fs->ctx, part_p); /* the server is not honest about the size */
            return st.err;
        }
        /* the transport aborted for a reason other than the user (e.g. unexpected 206) */
        if (r == BB_ERR_CANCELLED && !st.user_cancelled) r = BB_ERR_NETWORK;
        if (r == BB_ERR_CONFLICT && have > 0) { /* HTTP 416: stale range, start over */
            (void)fs->remove(fs->ctx, part_p);
            return BB_ERR_NETWORK;
        }
        if (r != BB_OK) return r; /* .part kept for BB_ERR_NETWORK / BB_ERR_CANCELLED */
    }

    /* 4. verify size, then checksum, before the file gets its real name */
    int64_t got_size = fs->size(fs->ctx, part_p);
    if (expected_size >= 0 && got_size != expected_size) {
        if (got_size > expected_size) { (void)fs->remove(fs->ctx, part_p); return BB_ERR_INTEGRITY; }
        return BB_ERR_NETWORK; /* incomplete: keep for resume */
    }
    char remote_hex[BB_SHA256_HEX_LEN];
    bb_status cr = bb_api_checksum_sha256(api, remote_path, remote_hex);
    if (cr == BB_OK) {
        char local_hex[BB_SHA256_HEX_LEN];
        r = bb_transfer_hash_file(fs, part_p, local_hex);
        if (r != BB_OK) return r;
        if (strcmp(local_hex, remote_hex) != 0) {
            (void)fs->remove(fs->ctx, part_p);
            return BB_ERR_INTEGRITY;
        }
    } else if (opts->require_checksum) {
        return cr == BB_ERR_NETWORK ? BB_ERR_NETWORK : BB_ERR_INTEGRITY;
    }

    /* 5. publish atomically */
    r = fs->rename(fs->ctx, part_p, final_p);
    if (r != BB_OK) return r;
    memcpy(final_path, final_p, strlen(final_p) + 1);
    return BB_OK;
}
