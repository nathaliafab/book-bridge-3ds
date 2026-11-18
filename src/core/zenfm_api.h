/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_ZENFM_API_H
#define BB_ZENFM_API_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bb_status.h"
#include "entry.h"
#include "http_transport.h"
#include "secret.h"

#define BB_BASE_URL_MAX 128
#define BB_API_TIMEOUT_S 30 /* ZenFM drops transfers with no progress for 30 s */

typedef struct bb_api {
    bb_http_transport *http;
    char base[BB_BASE_URL_MAX];
    char token[BB_TOKEN_MAX_LEN + 1];
    bool allow_loopback;
} bb_api;

/* Validates the base URL against net_policy and the token charset, then copies both. */
bb_status bb_api_init(bb_api *api, bb_http_transport *http, const char *base_url,
                      const char *token, bool allow_loopback);
void bb_api_wipe(bb_api *api);

/* GET /health (no token). version may be NULL. */
bb_status bb_api_health(bb_api *api, char *version, size_t version_size);

/* GET /api/v1/files?path=...  (one directory) */
bb_status bb_api_list(bb_api *api, const char *path, bb_entry_list *out);

/* GET /api/v1/search?path=...&q=...&limit=...  (recursive; caller must filter results) */
bb_status bb_api_search(bb_api *api, const char *root, const char *query, int limit,
                        bb_entry_list *out);

/* GET /api/v1/usage */
bb_status bb_api_usage(bb_api *api, int64_t *used, int64_t *total);

/* GET /api/v1/files/checksum?algorithm=sha256 */
bb_status bb_api_checksum_sha256(bb_api *api, const char *path, char hex[65]);

typedef struct bb_download_sink {
    bb_write_fn write;
    bb_status_fn on_status;   /* 200 or 206 expected; see bb_transfer for the resume logic */
    bb_progress_fn progress;
    void *ctx;
} bb_download_sink;

/* GET /api/v1/files/raw?path=...  with an optional Range (range_from < 0 = whole file). */
bb_status bb_api_download(bb_api *api, const char *path, int64_t range_from,
                          const bb_download_sink *sink);

/* PUT /api/v1/files/content?path=...  Refuses to overwrite unless overwrite is true. */
bb_status bb_api_upload(bb_api *api, const char *path, bb_read_fn read, void *ctx, int64_t len,
                        bb_progress_fn progress, void *progress_ctx, bool overwrite);

/* DELETE /api/v1/files?path=...   recursive=true only for folders the app created or .sdr data. */
bb_status bb_api_delete(bb_api *api, const char *path, bool recursive);

/*
 * One-time pairing: signs in with the owner password, creates a personal token and
 * signs out again. The password is never stored; the caller should wipe it afterwards.
 * NOT yet verified against a real ZenFM server (origin/CSRF checks)
 */
bb_status bb_api_pair(bb_http_transport *http, const char *base_url, bool allow_loopback,
                      const char *password, const char *token_name, long expires_in_seconds,
                      char *token_out, size_t token_out_size);

#endif
