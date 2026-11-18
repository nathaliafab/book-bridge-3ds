/* Tests: ZenFM API client and the resumable, verified download. Uses fakes only. */
#include "minitest.h"

#include "buffer.h"
#include "fakes.h"
#include "library.h"
#include "sha256.h"
#include "transfer.h"
#include "zenfm_api.h"

#define BASE "http://192.168.0.42:54321"
#define TOKEN "zfm_pat_EXAMPLEEXAMPLEEXAMPLE0123"

/* ---------- API ---------- */

static const char *g_body;
static int g_status;

static bb_http_result h_canned(fake_http *fh, const bb_http_request *req)
{
    (void)fh;
    return fake_reply(req, g_status, g_body, strlen(g_body), 4096);
}

static bb_api make_api(fake_http *fh)
{
    bb_api api;
    CHECK_INT(bb_api_init(&api, &fh->t, BASE, TOKEN, false), BB_OK);
    return api;
}

static void test_init(void)
{
    fake_http fh;
    fake_init(&fh, h_canned);
    bb_api api;
    CHECK_INT(bb_api_init(&api, &fh.t, "http://8.8.8.8:54321", TOKEN, false), BB_ERR_POLICY);
    CHECK_INT(bb_api_init(&api, &fh.t, "http://example.com", TOKEN, false), BB_ERR_POLICY);
    CHECK_INT(bb_api_init(&api, &fh.t, BASE, "bad token\r\n", false), BB_ERR_INVALID_ARG);
    CHECK_INT(bb_api_init(&api, &fh.t, BASE, TOKEN, false), BB_OK);
    bb_api_wipe(&api);
    CHECK(api.token[0] == '\0');
}

static void test_list_and_errors(void)
{
    fake_http fh;
    fake_init(&fh, h_canned);
    bb_api api = make_api(&fh);
    size_t len;
    char *j = read_fixture("files_listing.json", &len);
    g_body = j;
    g_status = 200;

    bb_entry_list l;
    bb_entry_list_init(&l);
    CHECK_INT(bb_api_list(&api, "/documents/Downloads/books", &l), BB_OK);
    CHECK_INT(l.count, 6);
    CHECK_STR(fh.method, "GET");
    CHECK_STR(fh.url, BASE "/api/v1/files?path=/documents/Downloads/books");
    CHECK_STR(fh.bearer, TOKEN);
    bb_entry_list_free(&l);

    bb_entry_list_init(&l);
    CHECK_INT(bb_api_list(&api, "/documents/M\xC3\xA1 \xE2\x80\x99s", &l), BB_OK);
    CHECK(strstr(fh.url, "path=/documents/M%C3%A1%20%E2%80%99s") != NULL);
    bb_entry_list_free(&l);

    bb_entry_list_init(&l);
    CHECK_INT(bb_api_list(&api, "/a/../etc", &l), BB_ERR_INVALID_ARG); /* never sent */
    int calls = fh.calls;
    CHECK_INT(bb_api_list(&api, "relative", &l), BB_ERR_INVALID_ARG);
    CHECK_INT(fh.calls, calls);

    g_body = "{\"title\":\"Unauthorized\",\"status\":401}";
    g_status = 401;
    CHECK_INT(bb_api_list(&api, "/documents", &l), BB_ERR_UNAUTHORIZED);
    g_status = 403;
    CHECK_INT(bb_api_list(&api, "/documents", &l), BB_ERR_FORBIDDEN);
    g_status = 404;
    CHECK_INT(bb_api_list(&api, "/documents", &l), BB_ERR_NOT_FOUND);
    g_status = 500;
    CHECK_INT(bb_api_list(&api, "/documents", &l), BB_ERR_SERVER);
    g_status = 200;
    g_body = "<html>captive portal</html>";
    CHECK_INT(bb_api_list(&api, "/documents", &l), BB_ERR_PARSE);
    CHECK_INT(l.count, 0);
    bb_entry_list_free(&l);
    free(j);
}

static bb_http_result h_neterr(fake_http *fh, const bb_http_request *req)
{
    (void)fh; (void)req;
    return fake_neterr();
}

static bb_http_result h_flood(fake_http *fh, const bb_http_request *req)
{
    (void)fh;
    static char chunk[8192];
    memset(chunk, ' ', sizeof chunk);
    bb_http_result r = {200, false, false};
    for (int i = 0; i < 100; i++) { /* 800 KB, above the 512 KB cap */
        if (req->sink(chunk, sizeof chunk, req->sink_ctx) != sizeof chunk) {
            r.aborted_by_callback = true;
            break;
        }
    }
    return r;
}

static void test_network_failures(void)
{
    fake_http fh;
    fake_init(&fh, h_neterr);
    bb_api api = make_api(&fh);
    bb_entry_list l;
    bb_entry_list_init(&l);
    CHECK_INT(bb_api_list(&api, "/documents", &l), BB_ERR_NETWORK);
    CHECK_INT(bb_api_health(&api, NULL, 0), BB_ERR_NETWORK);
    int64_t u, t;
    CHECK_INT(bb_api_usage(&api, &u, &t), BB_ERR_NETWORK);
    bb_entry_list_free(&l);

    fake_init(&fh, h_flood);
    api = make_api(&fh);
    bb_entry_list_init(&l);
    CHECK_INT(bb_api_list(&api, "/documents", &l), BB_ERR_TOO_BIG);
    bb_entry_list_free(&l);
}

static void test_health_usage_search(void)
{
    fake_http fh;
    fake_init(&fh, h_canned);
    bb_api api = make_api(&fh);
    size_t len;
    char ver[16];

    char *j = read_fixture("health.json", &len);
    g_body = j; g_status = 200;
    CHECK_INT(bb_api_health(&api, ver, sizeof ver), BB_OK);
    CHECK_STR(ver, "1.2.2");
    CHECK_STR(fh.url, BASE "/health");
    CHECK_STR(fh.bearer, ""); /* health never carries the token */
    free(j);

    j = read_fixture("usage.json", &len);
    g_body = j;
    int64_t used = 0, total = 0;
    CHECK_INT(bb_api_usage(&api, &used, &total), BB_OK);
    CHECK_INT(used, 273022976);
    CHECK_STR(fh.bearer, TOKEN);
    free(j);

    j = read_fixture("search_result.json", &len);
    g_body = j;
    bb_entry_list l;
    bb_entry_list_init(&l);
    CHECK_INT(bb_api_search(&api, "/documents", ".epub", 250, &l), BB_OK);
    CHECK_STR(fh.url, BASE "/api/v1/search?path=/documents&q=.epub&limit=250");
    bb_library_filter_books(&l);
    CHECK_INT(l.count, 3);
    bb_entry_list_free(&l);

    bb_entry_list_init(&l);
    CHECK_INT(bb_api_search(&api, "/", "a b&c=d", 5000, &l), BB_OK);
    CHECK_STR(fh.url, BASE "/api/v1/search?path=/&q=a%20b%26c%3Dd&limit=1000");
    CHECK_INT(bb_api_search(&api, "/", "", 10, &l), BB_ERR_INVALID_ARG);
    bb_entry_list_free(&l);
    free(j);
}

typedef struct up_ctx { const uint8_t *data; size_t len, pos; } up_ctx;

static size_t up_read(void *dst, size_t cap, void *c)
{
    up_ctx *u = c;
    size_t n = u->len - u->pos;
    if (n > cap) n = cap;
    memcpy(dst, u->data + u->pos, n);
    u->pos += n;
    return n;
}

static int g_up_status;
static size_t g_up_seen;

static bb_http_result h_upload(fake_http *fh, const bb_http_request *req)
{
    (void)fh;
    uint8_t buf[100];
    size_t n, total = 0;
    while ((n = req->body_read(buf, sizeof buf, req->body_ctx)) > 0 && n != SIZE_MAX) total += n;
    g_up_seen = total;
    bb_http_result r = {g_up_status, false, false};
    return r;
}

static void test_upload_delete(void)
{
    fake_http fh;
    fake_init(&fh, h_upload);
    bb_api api = make_api(&fh);
    uint8_t data[1000];
    memset(data, 7, sizeof data);
    up_ctx u = {data, sizeof data, 0};

    g_up_status = 201;
    CHECK_INT(bb_api_upload(&api, "/documents/x.epub", up_read, &u, (int64_t)sizeof data, NULL, NULL, false), BB_OK);
    CHECK_STR(fh.method, "PUT");
    CHECK_STR(fh.url, BASE "/api/v1/files/content?path=/documents/x.epub");
    CHECK(fake_has_header(&fh, "If-None-Match: *"));
    CHECK_STR(fh.ctype, "application/octet-stream");
    CHECK_INT(g_up_seen, 1000);

    u.pos = 0;
    g_up_status = 409;
    CHECK_INT(bb_api_upload(&api, "/documents/x.epub", up_read, &u, 1000, NULL, NULL, false), BB_ERR_CONFLICT);
    u.pos = 0;
    g_up_status = 413;
    CHECK_INT(bb_api_upload(&api, "/documents/x.epub", up_read, &u, 1000, NULL, NULL, false), BB_ERR_REMOTE_TOO_LARGE);
    u.pos = 0;
    g_up_status = 204;
    CHECK_INT(bb_api_upload(&api, "/documents/x.epub", up_read, &u, 1000, NULL, NULL, true), BB_OK);
    CHECK(!fake_has_header(&fh, "If-None-Match: *")); /* explicit overwrite only */
    CHECK_INT(bb_api_upload(&api, "/a/../x", up_read, &u, 1000, NULL, NULL, true), BB_ERR_INVALID_ARG);

    g_body = "";
    fake_init(&fh, h_canned);
    api = make_api(&fh);
    g_status = 204;
    CHECK_INT(bb_api_delete(&api, "/documents/x.epub", false), BB_OK);
    CHECK_STR(fh.method, "DELETE");
    CHECK_STR(fh.url, BASE "/api/v1/files?path=/documents/x.epub");
    CHECK_INT(bb_api_delete(&api, "/documents/x.sdr", true), BB_OK);
    CHECK_STR(fh.url, BASE "/api/v1/files?path=/documents/x.sdr&recursive=true");
    g_status = 404;
    CHECK_INT(bb_api_delete(&api, "/documents/gone.epub", false), BB_ERR_NOT_FOUND);
}

/* ---------- pairing ---------- */

static int g_pair_mode; /* 0 ok, 1 wrong password, 2 token creation forbidden */

static bb_http_result h_pair(fake_http *fh, const bb_http_request *req)
{
    (void)fh;
    size_t len;
    if (strstr(req->url, "/api/v1/session") && strcmp(req->method, "POST") == 0) {
        if (g_pair_mode == 1) {
            const char *p = "{\"title\":\"Unauthorized\",\"status\":401}";
            return fake_reply(req, 401, p, strlen(p), 512);
        }
        char *j = read_fixture("session.json", &len);
        bb_http_result r = fake_reply(req, 200, j, len, 512);
        free(j);
        return r;
    }
    if (strstr(req->url, "/api/v1/tokens")) {
        if (g_pair_mode == 2) return fake_reply(req, 403, "{}", 2, 512);
        char *j = read_fixture("token.json", &len);
        bb_http_result r = fake_reply(req, 201, j, len, 512);
        free(j);
        return r;
    }
    return fake_reply(req, 204, "", 0, 512); /* DELETE /session */
}

static void test_pair(void)
{
    fake_http fh;
    fake_init(&fh, h_pair);
    fh.secret = "S3cret-owner-pass";
    char token[300] = "";

    g_pair_mode = 0;
    CHECK_INT(bb_api_pair(&fh.t, BASE, false, "S3cret-owner-pass", "Book Bridge 3DS", 31536000, token, sizeof token), BB_OK);
    CHECK(bb_token_is_valid(token));
    CHECK_INT(fh.calls, 3);                          /* login, create token, logout */
    CHECK_INT(fh.body_requests_with_secret, 1);      /* password only ever sent once */
    CHECK(fh.clear_cookie_calls >= 1);
    CHECK_STR(fh.method, "DELETE");                  /* last call signs out */
    CHECK(fake_has_header(&fh, "Origin: " BASE));
    CHECK(fake_has_header(&fh, "X-ZenFM-CSRF: csrf_0123456789abcdef0123456789abcdef"));
    CHECK(fh.use_cookies);

    fake_init(&fh, h_pair);
    fh.secret = "wrong";
    token[0] = '\0';
    g_pair_mode = 1;
    CHECK_INT(bb_api_pair(&fh.t, BASE, false, "wrong", "x", 3600, token, sizeof token), BB_ERR_UNAUTHORIZED);
    CHECK_STR(token, "");
    CHECK_INT(fh.calls, 1); /* stops right after the failed login */
    CHECK(fh.clear_cookie_calls >= 1);

    fake_init(&fh, h_pair);
    g_pair_mode = 2;
    CHECK_INT(bb_api_pair(&fh.t, BASE, false, "pw", "x", 3600, token, sizeof token), BB_ERR_FORBIDDEN);
    CHECK_STR(token, "");
    CHECK(fh.clear_cookie_calls >= 1);

    g_pair_mode = 0;
    CHECK_INT(bb_api_pair(&fh.t, "http://8.8.8.8:54321", false, "pw", "x", 3600, token, sizeof token), BB_ERR_POLICY);
    CHECK_INT(bb_api_pair(&fh.t, BASE, false, "pw", "x", 3600, token, 10), BB_ERR_TOO_BIG);
}

/* ---------- transfer ---------- */

#define BLOB_LEN 10000
#define DIR "sdmc:/3ds/3dslibris/book"

typedef struct srv {
    uint8_t blob[BLOB_LEN];
    bool ignore_range;       /* answer 200 with the whole body to Range requests */
    bool corrupt_checksum;
    int checksum_status;     /* 0 = normal */
    size_t serve_len;        /* serve only this many bytes of the body (short read), 0 = all */
    int fail_status;         /* if set, raw returns this status */
    int raw_calls;
    int64_t last_range;
} srv;

static srv g_srv;

static void blob_init(void)
{
    memset(&g_srv, 0, sizeof g_srv);
    for (int i = 0; i < BLOB_LEN; i++) g_srv.blob[i] = (uint8_t)(i * 31 + 7);
}

static bb_http_result h_srv(fake_http *fh, const bb_http_request *req)
{
    (void)fh;
    if (strstr(req->url, "/api/v1/files/checksum")) {
        if (g_srv.checksum_status) return fake_reply(req, g_srv.checksum_status, "{}", 2, 512);
        bb_sha256 c;
        uint8_t d[BB_SHA256_DIGEST_LEN];
        char hex[BB_SHA256_HEX_LEN], json[200];
        bb_sha256_init(&c);
        bb_sha256_update(&c, g_srv.blob, BLOB_LEN);
        bb_sha256_final(&c, d);
        bb_sha256_to_hex(d, hex);
        if (g_srv.corrupt_checksum) hex[0] = hex[0] == '0' ? '1' : '0';
        int n = snprintf(json, sizeof json, "{\"algorithm\":\"sha256\",\"value\":\"%s\"}", hex);
        return fake_reply(req, 200, json, (size_t)n, 512);
    }
    if (strstr(req->url, "/api/v1/files/raw")) {
        g_srv.raw_calls++;
        g_srv.last_range = req->range_from;
        if (g_srv.fail_status) return fake_reply(req, g_srv.fail_status, "{}", 2, 512);
        size_t start = 0;
        int status = 200;
        if (req->range_from > 0 && !g_srv.ignore_range) {
            start = (size_t)req->range_from;
            status = 206;
        }
        size_t n = BLOB_LEN - start;
        if (g_srv.serve_len && g_srv.serve_len < n) n = g_srv.serve_len;
        return fake_reply(req, status, g_srv.blob + start, n, 1000);
    }
    return fake_reply(req, 404, "{}", 2, 512);
}

static bool file_equals_blob(memfs *m, const char *path)
{
    mfile *f = mem_find(m, path);
    return f && f->len == BLOB_LEN && memcmp(f->data, g_srv.blob, BLOB_LEN) == 0;
}

typedef struct world {
    fake_http fh;
    bb_api api;
    memfs mfs;
    bb_fs fs;
} world;

static void world_init(world *w)
{
    blob_init();
    memset(&w->mfs, 0, sizeof w->mfs);
    w->mfs.free_bytes = 50 * 1024 * 1024;
    w->fs = memfs_as_fs(&w->mfs);
    fake_init(&w->fh, h_srv);
    CHECK_INT(bb_api_init(&w->api, &w->fh.t, BASE, TOKEN, false), BB_OK);
}

static void test_transfer_ok(void)
{
    world w;
    world_init(&w);
    char out[320];
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/documents/x/Book.epub", BLOB_LEN, DIR, "Book.epub",
                                   NULL, NULL, out, sizeof out), BB_OK);
    CHECK_STR(out, DIR "/Book.epub");
    CHECK(file_equals_blob(&w.mfs, out));
    CHECK(!mem_find(&w.mfs, DIR "/Book.epub.part"));
    CHECK_INT(w.mfs.open_handles, 0);
    CHECK_INT(g_srv.last_range, -1);

    /* the same name again must not overwrite: it becomes "Book (1).epub" */
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/documents/x/Book.epub", BLOB_LEN, DIR, "Book.epub",
                                   NULL, NULL, out, sizeof out), BB_OK);
    CHECK_STR(out, DIR "/Book (1).epub");
    CHECK(mem_find(&w.mfs, DIR "/Book.epub") != NULL);
    mem_free_all(&w.mfs);
}

static void test_transfer_hostile_names(void)
{
    world w;
    world_init(&w);
    char out[320];
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/a.epub", BLOB_LEN, DIR, "../../boot.firm.epub",
                                   NULL, NULL, out, sizeof out), BB_OK);
    CHECK_STR(out, DIR "/boot.firm.epub"); /* path components stripped */
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/a.exe", BLOB_LEN, DIR, "payload.exe", NULL, NULL,
                                   out, sizeof out), BB_ERR_POLICY);
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/a", BLOB_LEN, DIR, "..", NULL, NULL, out,
                                   sizeof out), BB_ERR_INVALID_ARG);
    mem_free_all(&w.mfs);
}

static void test_transfer_resume(void)
{
    world w;
    world_init(&w);
    mem_put(&w.mfs, DIR "/Book.epub.part", g_srv.blob, 4000);
    char out[320];
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN, DIR, "Book.epub", NULL,
                                   NULL, out, sizeof out), BB_OK);
    CHECK_INT(g_srv.last_range, 4000);
    CHECK(file_equals_blob(&w.mfs, out));
    CHECK(!mem_find(&w.mfs, DIR "/Book.epub.part"));
    mem_free_all(&w.mfs);

    /* server ignores Range and sends 200 + the whole file: restart, no duplicated bytes */
    world_init(&w);
    g_srv.ignore_range = true;
    mem_put(&w.mfs, DIR "/Book.epub.part", g_srv.blob, 4000);
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN, DIR, "Book.epub", NULL,
                                   NULL, out, sizeof out), BB_OK);
    CHECK(file_equals_blob(&w.mfs, out));
    CHECK_INT(w.mfs.open_handles, 0);
    mem_free_all(&w.mfs);

    /* a .part larger than the expected size is discarded */
    world_init(&w);
    uint8_t junk[BLOB_LEN + 500];
    memset(junk, 1, sizeof junk);
    mem_put(&w.mfs, DIR "/Book.epub.part", junk, sizeof junk);
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN, DIR, "Book.epub", NULL,
                                   NULL, out, sizeof out), BB_OK);
    CHECK(file_equals_blob(&w.mfs, out));
    mem_free_all(&w.mfs);

    /* an already complete .part is verified and published without downloading again */
    world_init(&w);
    mem_put(&w.mfs, DIR "/Book.epub.part", g_srv.blob, BLOB_LEN);
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN, DIR, "Book.epub", NULL,
                                   NULL, out, sizeof out), BB_OK);
    CHECK_INT(g_srv.raw_calls, 0);
    CHECK(file_equals_blob(&w.mfs, out));
    mem_free_all(&w.mfs);
}

static void test_transfer_integrity(void)
{
    world w;
    char out[320];

    world_init(&w);
    g_srv.corrupt_checksum = true;
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN, DIR, "Book.epub", NULL,
                                   NULL, out, sizeof out), BB_ERR_INTEGRITY);
    CHECK(!mem_find(&w.mfs, DIR "/Book.epub"));       /* never published */
    CHECK(!mem_find(&w.mfs, DIR "/Book.epub.part"));  /* bad data discarded */
    mem_free_all(&w.mfs);

    world_init(&w); /* server cannot checksum: fail closed by default... */
    g_srv.checksum_status = 404;
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN, DIR, "Book.epub", NULL,
                                   NULL, out, sizeof out), BB_ERR_INTEGRITY);
    CHECK(!mem_find(&w.mfs, DIR "/Book.epub"));
    mem_free_all(&w.mfs);

    world_init(&w); /* ...unless the caller opts out */
    g_srv.checksum_status = 404;
    bb_transfer_opts o;
    bb_transfer_opts_default(&o);
    o.require_checksum = false;
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN, DIR, "Book.epub", &o, NULL,
                                   out, sizeof out), BB_OK);
    mem_free_all(&w.mfs);

    world_init(&w); /* short body: incomplete, keep the .part for resume */
    g_srv.serve_len = 6000;
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN, DIR, "Book.epub", NULL,
                                   NULL, out, sizeof out), BB_ERR_NETWORK);
    CHECK_INT(mem_find(&w.mfs, DIR "/Book.epub.part")->len, 6000);
    CHECK(!mem_find(&w.mfs, DIR "/Book.epub"));
    mem_free_all(&w.mfs);

    world_init(&w); /* the listing said smaller than what the server sends */
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN - 100, DIR, "Book.epub",
                                   NULL, NULL, out, sizeof out), BB_ERR_INTEGRITY);
    CHECK(!mem_find(&w.mfs, DIR "/Book.epub"));
    mem_free_all(&w.mfs);
}

static void test_transfer_errors(void)
{
    world w;
    char out[320];

    world_init(&w);
    w.mfs.free_bytes = 5000; /* less than the file */
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN, DIR, "Book.epub", NULL,
                                   NULL, out, sizeof out), BB_ERR_NO_SPACE);
    CHECK_INT(g_srv.raw_calls, 0);
    mem_free_all(&w.mfs);

    world_init(&w);
    w.mfs.free_bytes = BLOB_LEN + 100; /* fits, but not with the safety margin */
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN, DIR, "Book.epub", NULL,
                                   NULL, out, sizeof out), BB_ERR_NO_SPACE);
    mem_free_all(&w.mfs);

    world_init(&w);
    g_srv.fail_status = 404; /* error bodies must never end up inside a book file */
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN, DIR, "Book.epub", NULL,
                                   NULL, out, sizeof out), BB_ERR_NOT_FOUND);
    mfile *part = mem_find(&w.mfs, DIR "/Book.epub.part");
    CHECK(!part || part->len == 0);
    CHECK(!mem_find(&w.mfs, DIR "/Book.epub"));
    CHECK_INT(w.mfs.open_handles, 0);
    mem_free_all(&w.mfs);

    world_init(&w);
    g_srv.fail_status = 401;
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN, DIR, "Book.epub", NULL,
                                   NULL, out, sizeof out), BB_ERR_UNAUTHORIZED);
    mem_free_all(&w.mfs);
}

typedef struct cancel_ctx { int64_t after; int64_t seen; } cancel_ctx;

static bool cancel_after(void *c)
{
    cancel_ctx *cc = c;
    return cc->seen >= cc->after;
}

static void on_progress(int64_t done, int64_t total, void *c)
{
    cancel_ctx *cc = c;
    (void)total;
    cc->seen = done;
}

static void test_transfer_cancel(void)
{
    world w;
    world_init(&w);
    char out[320];
    cancel_ctx cc = {3000, 0};
    bb_transfer_hooks hooks = {cancel_after, on_progress, &cc};
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN, DIR, "Book.epub", NULL,
                                   &hooks, out, sizeof out), BB_ERR_CANCELLED);
    mfile *part = mem_find(&w.mfs, DIR "/Book.epub.part");
    CHECK(part != NULL);                 /* kept so the user can resume later */
    CHECK(part && part->len >= 3000 && part->len < BLOB_LEN);
    CHECK(!mem_find(&w.mfs, DIR "/Book.epub"));
    CHECK_INT(w.mfs.open_handles, 0);

    /* resume after the cancel */
    cc.after = 1 << 30;
    CHECK_INT(bb_transfer_download(&w.api, &w.fs, "/x/Book.epub", BLOB_LEN, DIR, "Book.epub", NULL,
                                   &hooks, out, sizeof out), BB_OK);
    CHECK(file_equals_blob(&w.mfs, out));
    mem_free_all(&w.mfs);
}

int main(void)
{
    RUN(test_init);
    RUN(test_list_and_errors);
    RUN(test_network_failures);
    RUN(test_health_usage_search);
    RUN(test_upload_delete);
    RUN(test_pair);
    RUN(test_transfer_ok);
    RUN(test_transfer_hostile_names);
    RUN(test_transfer_resume);
    RUN(test_transfer_integrity);
    RUN(test_transfer_errors);
    RUN(test_transfer_cancel);
    return TEST_RESULT();
}
