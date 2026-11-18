/* SPDX-License-Identifier: LicenseRef-TBD
 *
 * libcurl implementation of bb_http_transport.
 * STATUS: NOT YET COMPILED OR RUN ON HARDWARE. Review against the contract in http_transport.h.
 */
#include <curl/curl.h>
#include <stdio.h>
#include <string.h>

#include "platform.h"
#include "secret.h"

typedef struct io_state {
    const bb_http_request *req;
    bool status_sent;
    bool aborted;
    CURL *easy;
} io_state;

static CURL *g_easy;
static bb_http_transport g_transport;

static void send_status(io_state *s)
{
    if (s->status_sent) return;
    s->status_sent = true;
    long code = 0;
    curl_off_t clen = -1;
    curl_easy_getinfo(s->easy, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_getinfo(s->easy, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &clen);
    if (s->req->on_status && !s->req->on_status((int)code, (int64_t)clen, s->req->on_status_ctx))
        s->aborted = true;
}

static size_t write_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    io_state *s = userdata;
    size_t len = size * nmemb;
    send_status(s);
    if (s->aborted) return 0;
    if (!s->req->sink) return len; /* discard */
    if (s->req->sink(ptr, len, s->req->sink_ctx) != len) {
        s->aborted = true;
        return 0;
    }
    return len;
}

static size_t read_cb(char *dst, size_t size, size_t nmemb, void *userdata)
{
    io_state *s = userdata;
    size_t n = s->req->body_read(dst, size * nmemb, s->req->body_ctx);
    if (n == SIZE_MAX) { s->aborted = true; return CURL_READFUNC_ABORT; }
    return n;
}

static int xfer_cb(void *userdata, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal,
                   curl_off_t ulnow)
{
    io_state *s = userdata;
    if (!s->req->progress) return 0;
    bool keep = (ultotal > 0 || ulnow > 0)
                    ? s->req->progress((int64_t)ulnow, (int64_t)ultotal, s->req->progress_ctx)
                    : s->req->progress((int64_t)dlnow, (int64_t)dltotal, s->req->progress_ctx);
    if (!keep) s->aborted = true;
    return keep ? 0 : 1;
}

static bb_http_result perform(bb_http_transport *self, const bb_http_request *req)
{
    (void)self;
    bb_http_result res = {0, true, false};
    if (!g_easy) g_easy = curl_easy_init();
    if (!g_easy || !req || !req->url || !req->method) return res;
    CURL *h = g_easy;

    /* keep the cookie engine, but reset every per-request option */
    curl_easy_reset(h);
    io_state st = {req, false, false, h};

    curl_easy_setopt(h, CURLOPT_URL, req->url);
    curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "http,https"); /* the old CURLOPT_PROTOCOLS is deprecated */
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 0L);          /* never follow redirects */
    curl_easy_setopt(h, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L);          /* abort after timeout_s with no data */
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, (long)(req->timeout_s > 0 ? req->timeout_s : 30));
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_USERAGENT, "BookBridge-3DS");
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 1L);           /* HTTPS fails closed (no bundled CA); the app only uses private HTTP */
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 2L);
    if (req->use_cookies) curl_easy_setopt(h, CURLOPT_COOKIEFILE, ""); /* in-memory only */

    struct curl_slist *hdrs = NULL;
    char auth[BB_TOKEN_MAX_LEN + 32];
    if (req->bearer) {
        snprintf(auth, sizeof auth, "Authorization: Bearer %s", req->bearer);
        hdrs = curl_slist_append(hdrs, auth);
    }
    if (req->content_type) {
        char ct[128];
        snprintf(ct, sizeof ct, "Content-Type: %s", req->content_type);
        hdrs = curl_slist_append(hdrs, ct);
    }
    for (size_t i = 0; i < req->n_headers; i++) hdrs = curl_slist_append(hdrs, req->headers[i]);
    hdrs = curl_slist_append(hdrs, "Expect:"); /* no 100-continue round trip */
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, hdrs);

    if (req->range_from >= 0) {
        char range[40];
        snprintf(range, sizeof range, "%lld-", (long long)req->range_from);
        curl_easy_setopt(h, CURLOPT_RANGE, range);
    }

    if (strcmp(req->method, "GET") == 0) {
        curl_easy_setopt(h, CURLOPT_HTTPGET, 1L);
    } else if (req->body_read) {
        curl_easy_setopt(h, CURLOPT_UPLOAD, 1L);
        curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, req->method);
        curl_easy_setopt(h, CURLOPT_INFILESIZE_LARGE, (curl_off_t)req->body_len);
        curl_easy_setopt(h, CURLOPT_READFUNCTION, read_cb);
        curl_easy_setopt(h, CURLOPT_READDATA, &st);
    } else {
        curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, req->method);
        if (req->body) {
            curl_easy_setopt(h, CURLOPT_POSTFIELDS, req->body);
            curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)req->body_size);
        }
    }

    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &st);
    curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, xfer_cb);
    curl_easy_setopt(h, CURLOPT_XFERINFODATA, &st);

    CURLcode rc = curl_easy_perform(h);
    long code = 0;
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
    if (rc == CURLE_OK && !st.status_sent) send_status(&st); /* bodiless replies (204, ...) */

    res.status = (int)code;
    res.aborted_by_callback = st.aborted;
    res.transport_error = (rc != CURLE_OK && !st.aborted && code == 0);
    if (rc != CURLE_OK && !st.aborted && code != 0) res.transport_error = true; /* cut mid-body */
    curl_slist_free_all(hdrs);
    memset(auth, 0, sizeof auth);
    return res;
}

static void clear_cookies(bb_http_transport *self)
{
    (void)self;
    if (g_easy) curl_easy_setopt(g_easy, CURLOPT_COOKIELIST, "ALL");
}

void bb_platform_http_cleanup(void)
{
    if (g_easy) curl_easy_cleanup(g_easy);
    g_easy = NULL;
}

bb_http_transport *bb_platform_http(void)
{
    g_transport.perform = perform;
    g_transport.clear_cookies = clear_cookies;
    g_transport.impl = NULL;
    return &g_transport;
}
