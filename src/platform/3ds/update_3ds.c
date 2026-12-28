/* SPDX-License-Identifier: LicenseRef-TBD
 * Separate from transport_curl.c: GitHub needs normal certificate checks and redirects.
 */
#include <3ds.h>
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ca_roots.h"
#include "platform.h"
#include "transfer.h"

#define UPDATE_DIR "sdmc:/3ds/bookbridge"
#define UPDATE_FS_PATH "/3ds/bookbridge/update.cia"
#define UPDATE_PATH "sdmc:" UPDATE_FS_PATH
#define INSTALL_CHUNK (64 * 1024)

static int cancel_cb(void *ud, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un)
{
    (void)dt; (void)dn; (void)ut; (void)un;
    return *(volatile bool *)ud ? 1 : 0;
}

static bb_status https_get(const char *url, curl_write_callback sink, void *ctx, long max_s, volatile bool *cancel)
{
    CURL *h = curl_easy_init();
    if (!h) return BB_ERR_NOMEM;
    struct curl_blob roots = {(void *)BB_CA_ROOTS, sizeof BB_CA_ROOTS - 1, CURL_BLOB_NOCOPY};
    curl_easy_setopt(h, CURLOPT_URL, url);
    curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(h, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(h, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
    CURLcode rc = curl_easy_setopt(h, CURLOPT_CAINFO_BLOB, &roots);
    curl_easy_setopt(h, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(h, CURLOPT_TIMEOUT, max_s);
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_USERAGENT, "BookBridge-3DS");
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, sink);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, ctx);
    curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, cancel_cb);
    curl_easy_setopt(h, CURLOPT_XFERINFODATA, (void *)cancel);
    if (rc == CURLE_OK) rc = curl_easy_perform(h);
    curl_easy_cleanup(h);
    if (*cancel) return BB_ERR_CANCELLED;
    if (rc == CURLE_WRITE_ERROR) return BB_ERR_IO;
    return rc == CURLE_OK ? BB_OK : BB_ERR_NETWORK;
}

bool bb_platform_update_supported(void) { return !envIsHomebrew(); }

typedef struct json_buf {
    char *data;
    size_t len;
} json_buf;

static size_t json_sink(char *p, size_t size, size_t n, void *ud)
{
    json_buf *b = ud;
    size_t len = size * n;
    if (len > BB_RELEASE_JSON_MAX - b->len) return 0;
    memcpy(b->data + b->len, p, len);
    b->len += len;
    return len;
}

bb_status bb_platform_update_check(bb_release *out, volatile bool *cancel)
{
    json_buf b = {malloc(BB_RELEASE_JSON_MAX), 0};
    if (!b.data) return BB_ERR_NOMEM;
    bb_status r = https_get(BB_RELEASE_API_URL, json_sink, &b, 15L, cancel);
    if (r == BB_OK) r = bb_release_parse(b.data, b.len, out);
    free(b.data);
    return r;
}

typedef struct file_sink {
    FILE *f;
    uint32_t size;
    volatile uint32_t *done;
} file_sink;

static size_t cia_sink(char *p, size_t size, size_t n, void *ud)
{
    file_sink *s = ud;
    size_t len = size * n;
    if (len > s->size - *s->done || fwrite(p, 1, len, s->f) != len) return 0;
    *s->done += (uint32_t)len;
    return len;
}

void bb_platform_update_discard(void) { remove(UPDATE_PATH); }

bb_status bb_platform_update_download(const bb_release *rel, volatile bool *cancel, volatile uint32_t *done)
{
    *done = 0;
    bb_fs *fs = bb_platform_fs();
    bb_status r = bb_platform_mkdirs(UPDATE_DIR);
    if (r != BB_OK) return r;
    int64_t space = fs->free_space(fs->ctx, UPDATE_DIR);
    if (space >= 0 && space < 2 * (int64_t)rel->size) return BB_ERR_NO_SPACE;

    file_sink s = {fopen(UPDATE_PATH, "wb"), rel->size, done};
    if (!s.f) return BB_ERR_IO;
    r = https_get(rel->url, cia_sink, &s, 0L, cancel);
    if (fclose(s.f) != 0 && r == BB_OK) r = BB_ERR_IO;
    if (r != BB_OK) return r;

    char hex[BB_SHA256_HEX_LEN];
    if (*done != rel->size) return BB_ERR_INTEGRITY;
    r = bb_transfer_hash_file(fs, UPDATE_PATH, hex);
    if (r != BB_OK) return r;
    return strcmp(hex, rel->sha256) == 0 ? BB_OK : BB_ERR_INTEGRITY;
}

static Result check_title(bool *same)
{
    *same = false;
    u64 self = 0;
    Result rc = APT_GetProgramID(&self);
    if (R_FAILED(rc)) return rc;
    Handle file;
    rc = FSUSER_OpenFileDirectly(&file, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""), fsMakePath(PATH_ASCII, UPDATE_FS_PATH),
                                 FS_OPEN_READ, 0);
    if (R_FAILED(rc)) return rc;
    AM_TitleInfo info;
    memset(&info, 0, sizeof info);
    rc = AM_GetCiaFileInfo(MEDIATYPE_SD, &info, file);
    FSFILE_Close(file);
    if (R_SUCCEEDED(rc)) *same = info.titleID == self;
    return rc;
}

static Result write_cia(FILE *f, void *buf, volatile uint32_t *done, bool *read_error)
{
    Handle cia;
    Result rc = AM_StartCiaInstall(MEDIATYPE_SD, &cia);
    if (R_FAILED(rc)) return rc;
    u64 off = 0;
    size_t n;
    while ((n = fread(buf, 1, INSTALL_CHUNK, f)) > 0) {
        u32 written = 0;
        rc = FSFILE_Write(cia, &written, off, buf, (u32)n, FS_WRITE_FLUSH);
        if (R_SUCCEEDED(rc) && written != n) *read_error = true;
        if (R_FAILED(rc) || *read_error) break;
        off += n;
        *done = (uint32_t)off;
    }
    if (ferror(f)) *read_error = true;
    if (R_FAILED(rc) || *read_error) {
        AM_CancelCIAInstall(cia);
        return rc;
    }
    return AM_FinishCiaInstall(cia);
}

bb_status bb_platform_update_install(volatile uint32_t *done, unsigned long *code)
{
    *done = 0;
    *code = 0;
    Result rc = amInit();
    if (R_FAILED(rc)) { *code = (unsigned long)rc; return BB_ERR_FORBIDDEN; }
    bool same = false, io_error = false;
    bb_status r = BB_OK;
    rc = check_title(&same);
    if (R_SUCCEEDED(rc) && !same) r = BB_ERR_INTEGRITY;
    if (R_SUCCEEDED(rc) && r == BB_OK) {
        FILE *f = fopen(UPDATE_PATH, "rb");
        void *buf = malloc(INSTALL_CHUNK);
        if (!f || !buf) r = f ? BB_ERR_NOMEM : BB_ERR_IO;
        else rc = write_cia(f, buf, done, &io_error);
        free(buf);
        if (f) fclose(f);
    }
    amExit();
    if (R_FAILED(rc)) { *code = (unsigned long)rc; return BB_ERR_IO; }
    return io_error ? BB_ERR_IO : r;
}

void bb_platform_update_relaunch(void) { aptSetChainloaderToSelf(); }
