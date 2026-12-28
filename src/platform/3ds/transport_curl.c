/* SPDX-License-Identifier: LicenseRef-TBD
 *
 * libcurl implementation of bb_http_transport.
 */
#include <curl/curl.h>
#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <stdio.h>
#include <string.h>

#include "platform.h"
#include "secret.h"
#include "sha256.h"

typedef struct io_state {
    const bb_http_request *req;
    bool status_sent;
    bool aborted;
    CURL *easy;
} io_state;

static CURL *g_easy;
static bb_http_transport g_transport;
static char g_pin[BB_PIN_LEN]; /* public key the https device must present ("" = none: https is refused) */

void bb_platform_http_set_pin(const char *pin)
{
    snprintf(g_pin, sizeof g_pin, "%s", (pin && bb_pin_is_valid(pin)) ? pin : "");
}

static bool is_https(const char *url)
{
    return strncmp(url, "https://", 8) == 0;
}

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
    if (is_https(req->url) && g_pin[0]) {
        /* ZenFM's certificate is self-signed, so a CA chain cannot vouch for it: trust is the public key
         * the user accepted once. Any other key aborts the handshake before a byte (or the token) is sent. */
        char pin[BB_PIN_LEN + 12];
        snprintf(pin, sizeof pin, "sha256//%s", g_pin);
        curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 0L);
        curl_easy_setopt(h, CURLOPT_PINNEDPUBLICKEY, pin);
        curl_easy_setopt(h, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
    } else {
        curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 1L);       /* https without a pin fails closed (no bundled CA) */
        curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 2L);
    }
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
    res.transport_error = (rc != CURLE_OK && !st.aborted); /* includes a body cut short after the headers */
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
    return &g_transport;
}

/* ------------------------------------------------------------------ first contact: read the certificate */

/* SHA-256 of the certificate's public key (SubjectPublicKeyInfo), the same value curl compares to the pin. */
static bool pin_from_crt(const mbedtls_x509_crt *crt, char pin_out[BB_PIN_LEN], char fp_out[BB_FP_LEN])
{
    unsigned char der[1200]; /* mbedtls writes the key at the END of this buffer */
    int n = mbedtls_pk_write_pubkey_der((mbedtls_pk_context *)&crt->pk, der, sizeof der);
    if (n <= 0) return false;
    bb_sha256 c;
    uint8_t d[BB_SHA256_DIGEST_LEN];
    bb_sha256_init(&c);
    bb_sha256_update(&c, der + sizeof der - (size_t)n, (size_t)n);
    bb_sha256_final(&c, d);
    bb_sha256_to_b64(d, pin_out);
    for (int i = 0; i < 8; i++) /* "47:DE:C4:42:98:FC:1C:14" for the person to compare */
        snprintf(fp_out + i * 3, 4, i < 7 ? "%02X:" : "%02X", d[i]);
    return true;
}

typedef struct probe_state {
    CURL *h;
    char *pin, *fp;
    bool got;
    int backend; /* which TLS library curl reports, for the error message */
    int stage;   /* 0 = no TLS session seen, 1 = session without a peer certificate, 2 = key could not be written */
} probe_state;

/*
 * curl's TLS library here (mbedtls) does not fill CURLINFO_CERTINFO, so the certificate is read straight
 * from the TLS session curl opened. That session only exists while the transfer runs, hence the callbacks.
 */
static void grab_cert(probe_state *p)
{
    if (p->got) return;
    struct curl_tlssessioninfo *info = NULL;
    if (curl_easy_getinfo(p->h, CURLINFO_TLS_SSL_PTR, &info) != CURLE_OK || !info || !info->internals) return;
    p->backend = (int)info->backend;
    if (info->backend != CURLSSLBACKEND_MBEDTLS) return;
    p->stage = 1;
    const mbedtls_x509_crt *crt = mbedtls_ssl_get_peer_cert((const mbedtls_ssl_context *)info->internals);
    if (!crt) return;
    p->stage = 2;
    p->got = pin_from_crt(crt, p->pin, p->fp);
}

static size_t probe_header_cb(char *b, size_t size, size_t n, void *ud)
{
    (void)b;
    probe_state *p = ud;
    grab_cert(p);
    return p->got ? 0 : size * n; /* got what we came for: stop (the error code is ignored) */
}

static int probe_xfer_cb(void *ud, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un)
{
    (void)dt; (void)dn; (void)ut; (void)un;
    probe_state *p = ud;
    grab_cert(p);
    return p->got ? 1 : 0; /* the device is slow to answer after the handshake: no reason to wait for it */
}

bb_status bb_platform_probe_pin(const char *base_url, char pin_out[BB_PIN_LEN], char fp_out[BB_FP_LEN],
                                char *why, size_t why_size)
{
    if (why && why_size) why[0] = '\0';
    if (!base_url || !pin_out || !fp_out || !is_https(base_url)) return BB_ERR_INVALID_ARG;
    CURL *h = curl_easy_init();
    if (!h) return BB_ERR_NOMEM;
    probe_state st = {h, pin_out, fp_out, false, -1, 0};
    curl_easy_setopt(h, CURLOPT_URL, base_url);
    curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(h, CURLOPT_NOBODY, 1L); /* a bare HEAD: no token, no cookie, nothing private is sent */
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(h, CURLOPT_TIMEOUT, 40L); /* an e-reader can take 10+ s for the handshake */
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_USERAGENT, "BookBridge-3DS");
    curl_easy_setopt(h, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 0L); /* only to LOOK at the certificate; the user decides whether to trust it */
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, probe_header_cb);
    curl_easy_setopt(h, CURLOPT_HEADERDATA, &st);
    curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, probe_xfer_cb);
    curl_easy_setopt(h, CURLOPT_XFERINFODATA, &st);
    CURLcode rc = curl_easy_perform(h); /* the HTTP result does not matter, only that the handshake gave us a certificate */
    double t_tcp = 0, t_tls = 0;
    curl_easy_getinfo(h, CURLINFO_CONNECT_TIME, &t_tcp);
    curl_easy_getinfo(h, CURLINFO_APPCONNECT_TIME, &t_tls);
    curl_easy_cleanup(h);
    if (st.got) return BB_OK;
    if (why && why_size) {
        if (rc != CURLE_OK)
            snprintf(why, why_size, "%s (curl %d, %s)", curl_easy_strerror(rc), (int)rc,
                     t_tcp <= 0 ? "no TCP connection: wrong address or port?" : t_tls <= 0 ? "connected, TLS never finished" : "TLS done");
        else snprintf(why, why_size, "no certificate from the TLS session (backend %d, stage %d)", st.backend, st.stage);
    }
    return BB_ERR_NETWORK;
}
