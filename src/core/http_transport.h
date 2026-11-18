/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_HTTP_TRANSPORT_H
#define BB_HTTP_TRANSPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The only thing the core knows about the network. The 3DS build implements this
 * with libcurl (src/platform/3ds/transport_curl.c); tests implement it with fakes.
 *
 * Contract for implementations:
 *  - never follow redirects, only speak HTTP/HTTPS
 *  - enforce timeout_s (connect and "no progress"), and abort when a callback fails
 *  - send "Authorization: Bearer <bearer>" only when bearer != NULL
 *  - call on_status once, after the headers and before the first body byte
 */

/* Consumes data. Returning anything other than len aborts the transfer. */
typedef size_t (*bb_write_fn)(const void *data, size_t len, void *ctx);

/* Produces up to cap bytes of request body. Returns bytes written, 0 at the end, SIZE_MAX on error. */
typedef size_t (*bb_read_fn)(void *dst, size_t cap, void *ctx);

/* Called once with the HTTP status. Return false to abort without reading the body. */
typedef bool (*bb_status_fn)(int http_status, int64_t content_length, void *ctx);

/* Called periodically. Return false to cancel. */
typedef bool (*bb_progress_fn)(int64_t done, int64_t total, void *ctx);

typedef struct bb_http_request {
    const char *method;                 /* "GET", "PUT", "POST", "DELETE"            */
    const char *url;
    const char *bearer;                 /* NULL for unauthenticated calls            */
    const char *const *headers;         /* extra "Name: value" lines, already safe    */
    size_t n_headers;
    const char *content_type;           /* body type, if any                         */

    bb_read_fn body_read;               /* streaming upload, or NULL                 */
    void *body_ctx;
    int64_t body_len;                   /* exact Content-Length when body_read is set */
    const void *body;                   /* small in-memory body (JSON), or NULL      */
    size_t body_size;

    bb_write_fn sink;                   /* response body consumer, or NULL (discard) */
    void *sink_ctx;
    bb_status_fn on_status;
    void *on_status_ctx;
    bb_progress_fn progress;
    void *progress_ctx;

    int64_t range_from;                 /* >= 0 sends "Range: bytes=<n>-"            */
    int timeout_s;
    bool use_cookies;                   /* keep the session cookie (pairing only)    */
} bb_http_request;

typedef struct bb_http_result {
    int status;                         /* HTTP status, 0 if none                    */
    bool transport_error;               /* DNS/connect/TLS/timeout/abort             */
    bool aborted_by_callback;           /* a callback asked to stop                  */
} bb_http_result;

typedef struct bb_http_transport {
    bb_http_result (*perform)(struct bb_http_transport *self, const bb_http_request *req);
    /* Forget the session cookie (called after pairing). May be NULL. */
    void (*clear_cookies)(struct bb_http_transport *self);
    void *impl;
} bb_http_transport;

#endif
