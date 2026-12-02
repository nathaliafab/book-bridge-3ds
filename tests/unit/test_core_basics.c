/* Tests: secret, url, net_policy, status, buffer, sha256. */
#include "minitest.h"

#include "bb_status.h"
#include "buffer.h"
#include "net_policy.h"
#include "secret.h"
#include "sha256.h"
#include "url.h"

static void test_status(void)
{
    CHECK_INT(bb_status_from_http(200), BB_OK);
    CHECK_INT(bb_status_from_http(201), BB_OK);
    CHECK_INT(bb_status_from_http(204), BB_OK);
    CHECK_INT(bb_status_from_http(401), BB_ERR_UNAUTHORIZED);
    CHECK_INT(bb_status_from_http(409), BB_ERR_CONFLICT);
    CHECK_INT(bb_status_from_http(412), BB_ERR_CONFLICT); /* upload refused: file exists */
    CHECK_INT(bb_status_from_http(413), BB_ERR_REMOTE_TOO_LARGE);
    CHECK_INT(bb_status_from_http(500), BB_ERR_SERVER);
    CHECK_INT(bb_status_from_http(307), BB_ERR_REDIRECT); /* ZenFM redirects HTTP to HTTPS by default */
    CHECK_INT(bb_status_from_http(301), BB_ERR_REDIRECT);
    CHECK_INT(bb_status_from_http(399), BB_ERR_REDIRECT);
    CHECK_INT(bb_status_from_http(400), BB_ERR_SERVER);
    CHECK(strlen(bb_status_str(BB_ERR_INTEGRITY)) > 0);
    for (int i = 0; i <= BB_ERR_REDIRECT; i++) /* every code has a message */
        CHECK(strcmp(bb_status_str((bb_status)i), "unknown error") != 0);
    CHECK_STR(bb_status_str((bb_status)999), "unknown error");
    CHECK(strstr(bb_status_help(BB_ERR_NETWORK), "same Wi-Fi") != NULL);
    CHECK(strstr(bb_status_help(BB_ERR_UNAUTHORIZED), "ZenFM > Settings") != NULL);
    CHECK(strstr(bb_status_help(BB_ERR_REDIRECT), "https is the default") != NULL);
    CHECK_STR(bb_status_help(BB_ERR_IO), bb_status_str(BB_ERR_IO)); /* everything else falls back */
    CHECK_INT(bb_status_from_http(416), BB_ERR_SERVER);
    CHECK_INT(bb_status_from_http(403), BB_ERR_FORBIDDEN);
    CHECK_INT(bb_status_from_http(404), BB_ERR_NOT_FOUND);
    CHECK_INT(bb_status_from_http(429), BB_ERR_RATE_LIMITED);
    CHECK_INT(bb_status_from_http(302), BB_ERR_REDIRECT); /* never followed; reported so the UI can explain it */
    CHECK_INT(bb_status_from_http(0), BB_ERR_SERVER);
}

static void test_secret(void)
{
    CHECK(bb_token_is_valid("zfm_pat_EXAMPLEexampleEXAMPLEexample0123456789_-"));
    CHECK(!bb_token_is_valid(NULL));
    CHECK(!bb_token_is_valid(""));
    CHECK(!bb_token_is_valid("short"));
    CHECK(!bb_token_is_valid("abcdefgh\r\nX-Evil: 1")); /* header injection */
    CHECK(!bb_token_is_valid("abcdefghij\r\n"));  /* only valid chars plus CRLF */
    CHECK(!bb_token_is_valid("abcdefghij\n"));
    CHECK(!bb_token_is_valid("abcdefghij\r"));
    CHECK(!bb_token_is_valid("abc\0defghij"));    /* embedded NUL ends the string early: still checked */
    CHECK(!bb_token_is_valid("abcdefgh ijkl"));
    CHECK(!bb_token_is_valid("abcdefgh\"ijkl"));
    char big[300];
    memset(big, 'a', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    CHECK(!bb_token_is_valid(big));
    big[255] = '\0';
    CHECK(bb_token_is_valid(big));

    char secret[] = "hunter2hunter2";
    bb_secure_zero(secret, sizeof secret);
    for (size_t i = 0; i < sizeof secret; i++) CHECK(secret[i] == 0);
}

static void test_url_encode(void)
{
    char out[128];
    CHECK_INT(bb_url_encode("Frankenstein - Mary Shelley.epub", true, out, sizeof out),
              (int)strlen("Frankenstein%20-%20Mary%20Shelley.epub"));
    CHECK_STR(out, "Frankenstein%20-%20Mary%20Shelley.epub");
    bb_url_encode("/a/b c", true, out, sizeof out);
    CHECK_STR(out, "/a/b%20c");
    bb_url_encode("/a/b c", false, out, sizeof out);
    CHECK_STR(out, "%2Fa%2Fb%20c");
    bb_url_encode("Alice\xE2\x80\x99s [x] & y=z#1?", true, out, sizeof out);
    CHECK_STR(out, "Alice%E2%80%99s%20%5Bx%5D%20%26%20y%3Dz%231%3F");
    bb_url_encode(".epub", false, out, sizeof out);
    CHECK_STR(out, ".epub");
    char tiny[5];
    CHECK_INT(bb_url_encode("abcdef", true, tiny, sizeof tiny), -1);
    char six[6];
    CHECK_INT(bb_url_encode("a b", true, tiny, 5), -1); /* "a%20b" + NUL needs 6 */
    CHECK_INT(bb_url_encode("a b", true, six, sizeof six), 5);
    CHECK_STR(six, "a%20b");
    CHECK_INT(bb_url_encode(NULL, true, out, sizeof out), -1);
}

static void test_path_valid(void)
{
    char j[32];
    CHECK_INT(bb_path_join("/documents", "a.epub", j, sizeof j), BB_OK);
    CHECK_STR(j, "/documents/a.epub");
    CHECK_INT(bb_path_join("/", "a.epub", j, sizeof j), BB_OK);
    CHECK_STR(j, "/a.epub");
    CHECK_INT(bb_path_join("/a/", "b", j, sizeof j), BB_OK);
    CHECK_STR(j, "/a/b");
    CHECK_INT(bb_path_join("/a", "../x", j, sizeof j), BB_ERR_INVALID_ARG);
    CHECK_INT(bb_path_join("/a", "x/y", j, sizeof j), BB_ERR_INVALID_ARG);
    CHECK_INT(bb_path_join("/a", "..", j, sizeof j), BB_ERR_INVALID_ARG);
    CHECK_INT(bb_path_join("/a", "", j, sizeof j), BB_ERR_INVALID_ARG);
    CHECK_INT(bb_path_join("/a", "x\ny", j, sizeof j), BB_ERR_INVALID_ARG);
    CHECK_INT(bb_path_join("a", "x", j, sizeof j), BB_ERR_INVALID_ARG);
    CHECK_INT(bb_path_join("/documents", "a.epub", j, 8), BB_ERR_TOO_BIG);
    CHECK(bb_path_is_valid("/"));
    CHECK(bb_path_is_valid("/documents/Downloads/books"));
    CHECK(bb_path_is_valid("/a/.hidden/file.epub"));
    CHECK(bb_path_is_valid("/a/...three/x"));
    CHECK(!bb_path_is_valid("documents"));
    CHECK(!bb_path_is_valid(""));
    CHECK(!bb_path_is_valid(NULL));
    CHECK(!bb_path_is_valid("/a/../b"));
    CHECK(!bb_path_is_valid("/.."));
    CHECK(!bb_path_is_valid("/a/."));
    CHECK(!bb_path_is_valid("/a/./b"));
    CHECK(!bb_path_is_valid("/a/b\nc"));
    CHECK(!bb_path_is_valid("/a/b\x7f"));
    char longp[BB_PATH_MAX_LEN + 8];
    memset(longp, 'a', sizeof longp);
    longp[0] = '/';
    longp[BB_PATH_MAX_LEN] = '\0';
    CHECK(bb_path_is_valid(longp));
    longp[BB_PATH_MAX_LEN] = 'a';
    longp[BB_PATH_MAX_LEN + 1] = '\0';
    CHECK(!bb_path_is_valid(longp));
}

static void test_url_build(void)
{
    char out[256];
    CHECK_INT(bb_url_build("http://192.168.0.42:54321", "/health", NULL, NULL, out, sizeof out), BB_OK);
    CHECK_STR(out, "http://192.168.0.42:54321/health");
    CHECK_INT(bb_url_build("http://192.168.0.42:54321/", "/api/v1/files", "/documents/My Books", NULL,
                           out, sizeof out), BB_OK);
    CHECK_STR(out, "http://192.168.0.42:54321/api/v1/files?path=/documents/My%20Books");
    CHECK_INT(bb_url_build("http://h", "/api/v1/search", "/", "q=.epub&limit=10", out, sizeof out),
              BB_OK);
    CHECK_STR(out, "http://h/api/v1/search?path=/&q=.epub&limit=10");
    CHECK_INT(bb_url_build("http://h", "/x", NULL, "a=b", out, sizeof out), BB_OK);
    CHECK_STR(out, "http://h/x?a=b");
    CHECK_INT(bb_url_build("http://h", "x", NULL, NULL, out, sizeof out), BB_ERR_INVALID_ARG);
    CHECK_INT(bb_url_build("http://h", "/x", "/a/../b", NULL, out, sizeof out), BB_ERR_INVALID_ARG);
    char small[20];
    CHECK_INT(bb_url_build("http://192.168.0.42:54321", "/api/v1/files", "/a", NULL, small, sizeof small),
              BB_ERR_TOO_BIG);
}

static void test_net_policy(void)
{
    char u[64];
    CHECK(bb_net_base_url_from_text("http://10.0.0.45:54321", u, sizeof u));
    CHECK_STR(u, "http://10.0.0.45:54321");
    CHECK(bb_net_base_url_from_text("https://192.168.0.7:54321/", u, sizeof u)); /* ZenFM defaults to HTTPS: kept */
    CHECK_STR(u, "https://192.168.0.7:54321");
    CHECK(bb_net_base_url_from_text("  10.1.2.3", u, sizeof u)); /* bare address: HTTPS, default port */
    CHECK_STR(u, "https://10.1.2.3:54321");
    CHECK(bb_net_base_url_from_text("10.1.2.3:8443", u, sizeof u));
    CHECK_STR(u, "https://10.1.2.3:8443");
    CHECK(bb_net_base_url_from_text("http://172.16.0.9:8080/files?x=1", u, sizeof u));
    CHECK_STR(u, "http://172.16.0.9:8080");
    CHECK(!bb_net_base_url_from_text("http://8.8.8.8:54321", u, sizeof u));      /* public address */
    CHECK(!bb_net_base_url_from_text("http://example.com", u, sizeof u));        /* hostname */
    CHECK(!bb_net_base_url_from_text("http://user@10.0.0.5:1", u, sizeof u));    /* userinfo */
    CHECK(!bb_net_base_url_from_text("http://10.0.0.5:0", u, sizeof u));
    CHECK(!bb_net_base_url_from_text("http://10.0.0.5:99999", u, sizeof u));
    CHECK(!bb_net_base_url_from_text("http://10.0.0.5:", u, sizeof u));
    CHECK(!bb_net_base_url_from_text("http://10.0.0.5:0000801", u, sizeof u));  /* not silently port 80 */
    CHECK(!bb_net_base_url_from_text("http://10.0.0.5:80xyz", u, sizeof u));
    CHECK(!bb_net_base_url_from_text("http://010.0.0.5", u, sizeof u));          /* leading zero */
    CHECK(!bb_net_base_url_from_text("", u, sizeof u));
    CHECK(!bb_net_base_url_from_text(NULL, u, sizeof u));
    CHECK_INT(bb_net_check_base_url("http://192.168.0.42:54321", false), BB_NET_OK);
    CHECK_INT(bb_net_check_base_url("http://192.168.0.42:54321/", false), BB_NET_OK);
    CHECK_INT(bb_net_check_base_url("http://172.16.0.1", false), BB_NET_OK);
    CHECK_INT(bb_net_check_base_url("http://172.31.255.255", false), BB_NET_OK);
    CHECK_INT(bb_net_check_base_url("http://169.254.1.1", false), BB_NET_OK);
    CHECK_INT(bb_net_check_base_url("http://172.32.0.1", false), BB_NET_PUBLIC_IP_OVER_HTTP);
    CHECK_INT(bb_net_check_base_url("http://172.15.0.1", false), BB_NET_PUBLIC_IP_OVER_HTTP);
    CHECK_INT(bb_net_check_base_url("http://8.8.8.8", false), BB_NET_PUBLIC_IP_OVER_HTTP);
    CHECK_INT(bb_net_check_base_url("http://127.0.0.1:8080", false), BB_NET_PUBLIC_IP_OVER_HTTP);
    CHECK_INT(bb_net_check_base_url("http://127.0.0.1:8080", true), BB_NET_OK);
    CHECK_INT(bb_net_check_base_url("http://example.com", false), BB_NET_HOSTNAME_OVER_HTTP);
    CHECK_INT(bb_net_check_base_url("http://kindle.local:54321", false), BB_NET_HOSTNAME_OVER_HTTP);
    CHECK_INT(bb_net_check_base_url("http://192.168.0.1.evil.com", false), BB_NET_HOSTNAME_OVER_HTTP);
    CHECK_INT(bb_net_check_base_url("http://192.168.0.042", false), BB_NET_HOSTNAME_OVER_HTTP);
    CHECK_INT(bb_net_check_base_url("http://0x7f.0.0.1", false), BB_NET_HOSTNAME_OVER_HTTP);
    CHECK_INT(bb_net_check_base_url("http://192.168.0.256", false), BB_NET_HOSTNAME_OVER_HTTP);
    CHECK_INT(bb_net_check_base_url("http://192.168.1", false), BB_NET_HOSTNAME_OVER_HTTP);
    CHECK_INT(bb_net_check_base_url("http://[::1]:8080", true), BB_NET_HOSTNAME_OVER_HTTP);
    CHECK_INT(bb_net_check_base_url("http://user:pw@192.168.0.1", false), BB_NET_HAS_USERINFO);
    CHECK_INT(bb_net_check_base_url("http://evil.com@192.168.0.1", false), BB_NET_HAS_USERINFO);
    CHECK_INT(bb_net_check_base_url("http://192.168.0.1:99999", false), BB_NET_BAD_PORT);
    CHECK_INT(bb_net_check_base_url("http://192.168.0.1:0", false), BB_NET_BAD_PORT);
    CHECK_INT(bb_net_check_base_url("http://192.168.0.1:", false), BB_NET_BAD_PORT);
    CHECK_INT(bb_net_check_base_url("http://192.168.0.1:80a", false), BB_NET_BAD_PORT);
    CHECK_INT(bb_net_check_base_url("http://192.168.0.1/path", false), BB_NET_BAD_URL);
    CHECK_INT(bb_net_check_base_url("http://192.168.0.1?x=1", false), BB_NET_BAD_URL);
    CHECK_INT(bb_net_check_base_url("http://192.168.0.1#@evil", false), BB_NET_BAD_URL);
    CHECK_INT(bb_net_check_base_url("http://192.168.0.1\\@evil", false), BB_NET_BAD_URL);
    CHECK_INT(bb_net_check_base_url("http://192.168.0.1 ", false), BB_NET_BAD_URL);
    CHECK_INT(bb_net_check_base_url("http://", false), BB_NET_BAD_URL);
    CHECK_INT(bb_net_check_base_url("http://:80", false), BB_NET_BAD_URL);
    CHECK_INT(bb_net_check_base_url("ftp://192.168.0.1", false), BB_NET_BAD_SCHEME);
    CHECK_INT(bb_net_check_base_url("192.168.0.1", false), BB_NET_BAD_SCHEME);
    CHECK_INT(bb_net_check_base_url("HTTP://192.168.0.1", false), BB_NET_BAD_SCHEME);
    CHECK_INT(bb_net_check_base_url(NULL, false), BB_NET_BAD_URL);
    CHECK_INT(bb_net_check_base_url("https://example.com", false), BB_NET_OK);
    CHECK_INT(bb_net_check_base_url("https://example.com:8443/", false), BB_NET_OK);
    CHECK_INT(bb_net_check_base_url("https://user@example.com", false), BB_NET_HAS_USERINFO);
    CHECK(bb_net_ipv4_is_private("192.168.0.1", false));
    CHECK(!bb_net_ipv4_is_private("192.169.0.1", false));
    CHECK(!bb_net_ipv4_is_private(NULL, false));
}

static void test_buffer(void)
{
    bb_buf b;
    bb_buf_init(&b, 10);
    CHECK_INT(bb_buf_write("hello", 5, &b), 5);
    CHECK_INT(bb_buf_write("world", 5, &b), 5);
    CHECK(!b.overflow);
    CHECK_STR(bb_buf_cstr(&b), "helloworld");
    CHECK_INT(bb_buf_write("!", 1, &b), 0); /* over the cap */
    CHECK(b.overflow);
    CHECK_INT(b.len, 10);
    bb_buf_free(&b);

    bb_buf c;
    bb_buf_init(&c, 100);
    CHECK_INT(bb_buf_write("x", 200, &c), 0); /* single oversized write */
    CHECK(c.overflow);
    bb_buf_free(&c);
}

static void hex_of(const void *data, size_t len, char out[BB_SHA256_HEX_LEN])
{
    bb_sha256 c;
    uint8_t d[BB_SHA256_DIGEST_LEN];
    bb_sha256_init(&c);
    bb_sha256_update(&c, data, len);
    bb_sha256_final(&c, d);
    bb_sha256_to_hex(d, out);
}

static void test_sha256(void)
{
    char hex[BB_SHA256_HEX_LEN];
    hex_of("", 0, hex);
    CHECK_STR(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    hex_of("abc", 3, hex);
    CHECK_STR(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    /* base64 form, as libcurl wants it after "sha256//" (known values: openssl dgst -sha256 -binary | base64) */
    char b64[BB_SHA256_B64_LEN];
    bb_sha256 bc;
    uint8_t bd[BB_SHA256_DIGEST_LEN];
    bb_sha256_init(&bc);
    bb_sha256_final(&bc, bd);
    bb_sha256_to_b64(bd, b64);
    CHECK_STR(b64, "47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSuFU=");
    bb_sha256_init(&bc);
    bb_sha256_update(&bc, "abc", 3);
    bb_sha256_final(&bc, bd);
    bb_sha256_to_b64(bd, b64);
    CHECK_STR(b64, "ungWv48Bz+pBQUDeXa4iI7ADYaOWF3qctBD/YfIAFa0=");
    const char *two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    hex_of(two, strlen(two), hex);
    CHECK_STR(hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    /* one million 'a', fed in odd-sized chunks */
    bb_sha256 c;
    uint8_t d[BB_SHA256_DIGEST_LEN];
    char chunk[777];
    memset(chunk, 'a', sizeof chunk);
    bb_sha256_init(&c);
    size_t left = 1000000;
    while (left) {
        size_t n = left < sizeof chunk ? left : sizeof chunk;
        bb_sha256_update(&c, chunk, n);
        left -= n;
    }
    bb_sha256_final(&c, d);
    bb_sha256_to_hex(d, hex);
    CHECK_STR(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

int main(void)
{
    RUN(test_status);
    RUN(test_secret);
    RUN(test_url_encode);
    RUN(test_path_valid);
    RUN(test_url_build);
    RUN(test_net_policy);
    RUN(test_buffer);
    RUN(test_sha256);
    return TEST_RESULT();
}
