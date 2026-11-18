/* SPDX-License-Identifier: LicenseRef-TBD */
#include "zenfm_api.h"

#include <stdio.h>
#include <string.h>

#include "buffer.h"
#include "net_policy.h"
#include "url.h"
#include "zenfm_json.h"

bb_status bb_api_init(bb_api *api, bb_http_transport *http, const char *base_url,
                      const char *token, bool allow_loopback)
{
    if (!api || !http || !base_url || !token) return BB_ERR_INVALID_ARG;
    memset(api, 0, sizeof *api);
    if (bb_net_check_base_url(base_url, allow_loopback) != BB_NET_OK) return BB_ERR_POLICY;
    if (!bb_token_is_valid(token)) return BB_ERR_INVALID_ARG;
    if (strlen(base_url) >= sizeof api->base) return BB_ERR_TOO_BIG;
    api->http = http;
    api->allow_loopback = allow_loopback;
    strcpy(api->base, base_url);
    strcpy(api->token, token);
    return BB_OK;
}

void bb_api_wipe(bb_api *api)
{
    if (api) bb_secure_zero(api, sizeof *api);
}

/* Runs one JSON request/response exchange into body. */
static bb_status exchange(bb_api *api, const char *method, const char *url, bool auth,
                          bb_buf *body, int *http_status)
{
    bb_http_request req;
    memset(&req, 0, sizeof req);
    req.method = method;
    req.url = url;
    req.bearer = auth ? api->token : NULL;
    req.sink = bb_buf_write;
    req.sink_ctx = body;
    req.range_from = -1;
    req.timeout_s = BB_API_TIMEOUT_S;

    bb_http_result res = api->http->perform(api->http, &req);
    *http_status = res.status;
    if (body->overflow) return BB_ERR_TOO_BIG;
    if (res.transport_error || res.status == 0) return BB_ERR_NETWORK;
    return bb_status_from_http(res.status);
}

bb_status bb_api_health(bb_api *api, char *version, size_t version_size)
{
    char url[512];
    bb_status r = bb_url_build(api->base, "/health", NULL, NULL, url, sizeof url);
    if (r != BB_OK) return r;
    bb_buf body;
    bb_buf_init(&body, 4096);
    int code = 0;
    r = exchange(api, "GET", url, false, &body, &code);
    if (r == BB_OK) {
        const char *s = bb_buf_cstr(&body);
        char tmp[32];
        r = s ? bb_json_parse_health(s, body.len, version ? version : tmp,
                                     version ? version_size : sizeof tmp)
              : BB_ERR_NOMEM;
    }
    bb_buf_free(&body);
    return r;
}

static bb_status get_listing(bb_api *api, const char *url, bb_entry_list *out)
{
    bb_buf body;
    bb_buf_init(&body, BB_JSON_MAX_BYTES);
    int code = 0;
    bb_status r = exchange(api, "GET", url, true, &body, &code);
    if (r == BB_OK) {
        const char *s = bb_buf_cstr(&body);
        r = s ? bb_json_parse_listing(s, body.len, out) : BB_ERR_NOMEM;
    }
    bb_buf_free(&body);
    return r;
}

bb_status bb_api_list(bb_api *api, const char *path, bb_entry_list *out)
{
    if (!api || !path || !out) return BB_ERR_INVALID_ARG;
    char url[2048];
    bb_status r = bb_url_build(api->base, "/api/v1/files", path, NULL, url, sizeof url);
    return r == BB_OK ? get_listing(api, url, out) : r;
}

bb_status bb_api_search(bb_api *api, const char *root, const char *query, int limit,
                        bb_entry_list *out)
{
    if (!api || !root || !query || !out || query[0] == '\0' || strlen(query) > 256)
        return BB_ERR_INVALID_ARG;
    if (limit < 1) limit = 1;
    if (limit > 1000) limit = 1000;
    char enc[800], extra[900], url[2048];
    if (bb_url_encode(query, false, enc, sizeof enc) < 0) return BB_ERR_TOO_BIG;
    if (snprintf(extra, sizeof extra, "q=%s&limit=%d", enc, limit) >= (int)sizeof extra)
        return BB_ERR_TOO_BIG;
    bb_status r = bb_url_build(api->base, "/api/v1/search", root, extra, url, sizeof url);
    return r == BB_OK ? get_listing(api, url, out) : r;
}

bb_status bb_api_usage(bb_api *api, int64_t *used, int64_t *total)
{
    char url[512];
    bb_status r = bb_url_build(api->base, "/api/v1/usage", NULL, NULL, url, sizeof url);
    if (r != BB_OK) return r;
    bb_buf body;
    bb_buf_init(&body, 4096);
    int code = 0;
    r = exchange(api, "GET", url, true, &body, &code);
    if (r == BB_OK) {
        const char *s = bb_buf_cstr(&body);
        r = s ? bb_json_parse_usage(s, body.len, used, total) : BB_ERR_NOMEM;
    }
    bb_buf_free(&body);
    return r;
}

bb_status bb_api_checksum_sha256(bb_api *api, const char *path, char hex[65])
{
    if (!api || !path || !hex) return BB_ERR_INVALID_ARG;
    char url[2048];
    bb_status r = bb_url_build(api->base, "/api/v1/files/checksum", path, "algorithm=sha256", url,
                               sizeof url);
    if (r != BB_OK) return r;
    bb_buf body;
    bb_buf_init(&body, 4096);
    int code = 0;
    r = exchange(api, "GET", url, true, &body, &code);
    if (r == BB_OK) {
        const char *s = bb_buf_cstr(&body);
        r = s ? bb_json_parse_checksum_sha256(s, body.len, hex) : BB_ERR_NOMEM;
    }
    bb_buf_free(&body);
    return r;
}

bb_status bb_api_download(bb_api *api, const char *path, int64_t range_from,
                          const bb_download_sink *sink)
{
    if (!api || !path || !sink || !sink->write) return BB_ERR_INVALID_ARG;
    char url[2048];
    bb_status r = bb_url_build(api->base, "/api/v1/files/raw", path, NULL, url, sizeof url);
    if (r != BB_OK) return r;

    bb_http_request req;
    memset(&req, 0, sizeof req);
    req.method = "GET";
    req.url = url;
    req.bearer = api->token;
    req.sink = sink->write;
    req.sink_ctx = sink->ctx;
    req.on_status = sink->on_status;
    req.on_status_ctx = sink->ctx;
    req.progress = sink->progress;
    req.progress_ctx = sink->ctx;
    req.range_from = range_from;
    req.timeout_s = BB_API_TIMEOUT_S;

    bb_http_result res = api->http->perform(api->http, &req);
    /* A refusing HTTP status wins over "aborted": on_status aborts on 4xx/5xx by design. */
    if (res.status != 0 && (res.status < 200 || res.status >= 300)) {
        if (res.status == 416) return BB_ERR_CONFLICT; /* range no longer valid: caller restarts */
        return bb_status_from_http(res.status);
    }
    if (res.aborted_by_callback) return BB_ERR_CANCELLED;
    if (res.transport_error || res.status == 0) return BB_ERR_NETWORK;
    return BB_OK;
}

bb_status bb_api_upload(bb_api *api, const char *path, bb_read_fn read, void *ctx, int64_t len,
                        bb_progress_fn progress, void *progress_ctx, bool overwrite)
{
    if (!api || !path || !read || len < 0) return BB_ERR_INVALID_ARG;
    char url[2048];
    bb_status r = bb_url_build(api->base, "/api/v1/files/content", path, NULL, url, sizeof url);
    if (r != BB_OK) return r;

    static const char *const no_overwrite[] = {"If-None-Match: *"};
    bb_buf resp;
    bb_buf_init(&resp, 8192);

    bb_http_request req;
    memset(&req, 0, sizeof req);
    req.method = "PUT";
    req.url = url;
    req.bearer = api->token;
    req.content_type = "application/octet-stream";
    req.body_read = read;
    req.body_ctx = ctx;
    req.body_len = len;
    if (!overwrite) { req.headers = no_overwrite; req.n_headers = 1; }
    req.sink = bb_buf_write;
    req.sink_ctx = &resp;
    req.progress = progress;
    req.progress_ctx = progress_ctx;
    req.range_from = -1;
    req.timeout_s = BB_API_TIMEOUT_S;

    bb_http_result res = api->http->perform(api->http, &req);
    bb_buf_free(&resp);
    if (res.aborted_by_callback) return BB_ERR_CANCELLED;
    if (res.transport_error || res.status == 0) return BB_ERR_NETWORK;
    return bb_status_from_http(res.status);
}

bb_status bb_api_delete(bb_api *api, const char *path, bool recursive)
{
    if (!api || !path) return BB_ERR_INVALID_ARG;
    char url[2048];
    bb_status r = bb_url_build(api->base, "/api/v1/files", path, recursive ? "recursive=true" : NULL,
                               url, sizeof url);
    if (r != BB_OK) return r;
    bb_buf body;
    bb_buf_init(&body, 8192);
    int code = 0;
    r = exchange(api, "DELETE", url, true, &body, &code);
    bb_buf_free(&body);
    return r;
}

bb_status bb_api_pair(bb_http_transport *http, const char *base_url, bool allow_loopback,
                      const char *password, const char *token_name, long expires_in_seconds,
                      char *token_out, size_t token_out_size)
{
    if (!http || !base_url || !password || !token_name || !token_out || token_out_size == 0)
        return BB_ERR_INVALID_ARG;
    if (bb_net_check_base_url(base_url, allow_loopback) != BB_NET_OK) return BB_ERR_POLICY;

    char origin[BB_BASE_URL_MAX + 16];
    size_t blen = strlen(base_url);
    while (blen > 0 && base_url[blen - 1] == '/') blen--;
    if (snprintf(origin, sizeof origin, "Origin: %.*s", (int)blen, base_url) >= (int)sizeof origin)
        return BB_ERR_TOO_BIG;

    char url[512], body[2200];
    char csrf[256], csrf_header[300];
    bb_status r;
    int code = 0;

    /* 1. sign in -> session cookie (kept by the transport) + csrfToken */
    r = bb_url_build(base_url, "/api/v1/session", NULL, NULL, url, sizeof url);
    if (r != BB_OK) return r;
    r = bb_json_build_login(password, body, sizeof body);
    if (r != BB_OK) return r;

    const char *hdrs1[] = {origin};
    bb_buf resp;
    bb_buf_init(&resp, 8192);
    bb_http_request req;
    memset(&req, 0, sizeof req);
    req.method = "POST";
    req.url = url;
    req.headers = hdrs1;
    req.n_headers = 1;
    req.content_type = "application/json";
    req.body = body;
    req.body_size = strlen(body);
    req.sink = bb_buf_write;
    req.sink_ctx = &resp;
    req.range_from = -1;
    req.timeout_s = BB_API_TIMEOUT_S;
    req.use_cookies = true;
    bb_http_result res = http->perform(http, &req);
    bb_secure_zero(body, sizeof body);
    code = res.status;
    r = (res.transport_error || code == 0) ? BB_ERR_NETWORK : bb_status_from_http(code);
    if (r == BB_OK) {
        const char *s = bb_buf_cstr(&resp);
        r = s ? bb_json_parse_csrf(s, resp.len, csrf, sizeof csrf) : BB_ERR_NOMEM;
    }
    bb_buf_free(&resp);
    if (r != BB_OK) { if (http->clear_cookies) http->clear_cookies(http); return r; }
    if (snprintf(csrf_header, sizeof csrf_header, "X-ZenFM-CSRF: %s", csrf) >= (int)sizeof csrf_header)
        r = BB_ERR_TOO_BIG;

    /* 2. create a personal token */
    char token[BB_TOKEN_MAX_LEN + 1] = {0};
    if (r == BB_OK) r = bb_url_build(base_url, "/api/v1/tokens", NULL, NULL, url, sizeof url);
    if (r == BB_OK) r = bb_json_build_create_token(token_name, expires_in_seconds, body, sizeof body);
    if (r == BB_OK) {
        const char *hdrs2[] = {origin, csrf_header};
        bb_buf_init(&resp, 8192);
        memset(&req, 0, sizeof req);
        req.method = "POST";
        req.url = url;
        req.headers = hdrs2;
        req.n_headers = 2;
        req.content_type = "application/json";
        req.body = body;
        req.body_size = strlen(body);
        req.sink = bb_buf_write;
        req.sink_ctx = &resp;
        req.range_from = -1;
        req.timeout_s = BB_API_TIMEOUT_S;
        req.use_cookies = true;
        res = http->perform(http, &req);
        code = res.status;
        r = (res.transport_error || code == 0) ? BB_ERR_NETWORK : bb_status_from_http(code);
        if (r == BB_OK) {
            const char *s = bb_buf_cstr(&resp);
            r = s ? bb_json_parse_token(s, resp.len, token, sizeof token) : BB_ERR_NOMEM;
        }
        bb_secure_zero(resp.data, resp.cap);
        bb_buf_free(&resp);
    }

    /* 3. sign out (best effort) and forget the cookie */
    if (bb_url_build(base_url, "/api/v1/session", NULL, NULL, url, sizeof url) == BB_OK) {
        const char *hdrs3[] = {origin, csrf_header};
        memset(&req, 0, sizeof req);
        req.method = "DELETE";
        req.url = url;
        req.headers = hdrs3;
        req.n_headers = 2;
        req.range_from = -1;
        req.timeout_s = BB_API_TIMEOUT_S;
        req.use_cookies = true;
        (void)http->perform(http, &req);
    }
    if (http->clear_cookies) http->clear_cookies(http);
    bb_secure_zero(csrf, sizeof csrf);
    bb_secure_zero(csrf_header, sizeof csrf_header);

    if (r == BB_OK) {
        if (strlen(token) >= token_out_size) r = BB_ERR_TOO_BIG;
        else strcpy(token_out, token);
    }
    bb_secure_zero(token, sizeof token);
    return r;
}
