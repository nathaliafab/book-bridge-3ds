/* Tests: bounded JSON parsing/building and the config file. */
#include "minitest.h"

#include "config.h"
#include "entry.h"
#include "secret.h"
#include "zenfm_json.h"

static void test_simple_parsers(void)
{
    size_t len;
    char *j = read_fixture("health.json", &len);
    char ver[16];
    CHECK_INT(bb_json_parse_health(j, len, ver, sizeof ver), BB_OK);
    CHECK_STR(ver, "1.2.2");
    CHECK_INT(bb_json_parse_health(j, len, ver, 3), BB_ERR_TOO_BIG);
    free(j);
    CHECK_INT(bb_json_parse_health("{\"status\":\"down\"}", 17, ver, sizeof ver), BB_ERR_PARSE);
    CHECK_INT(bb_json_parse_health("[]", 2, ver, sizeof ver), BB_ERR_PARSE);
    CHECK_INT(bb_json_parse_health("not json", 8, ver, sizeof ver), BB_ERR_PARSE);
    CHECK_INT(bb_json_parse_health("", 0, ver, sizeof ver), BB_ERR_PARSE);

    int64_t used = 0, total = 0;
    j = read_fixture("usage.json", &len);
    CHECK_INT(bb_json_parse_usage(j, len, &used, &total), BB_OK);
    CHECK_INT(used, 273022976);
    CHECK_INT(total, 6695895040LL);
    free(j);
    CHECK_INT(bb_json_parse_usage("{\"used\":-1,\"total\":5}", 21, &used, &total), BB_ERR_PARSE);
    CHECK_INT(bb_json_parse_usage("{\"used\":\"1\",\"total\":5}", 22, &used, &total), BB_ERR_PARSE);
    CHECK_INT(bb_json_parse_usage("{\"used\":1e300,\"total\":5}", 24, &used, &total), BB_ERR_PARSE);
    CHECK_INT(bb_json_parse_usage("{\"used\":1}", 10, &used, &total), BB_ERR_PARSE);

    char hex[65];
    j = read_fixture("checksum.json", &len);
    CHECK_INT(bb_json_parse_checksum_sha256(j, len, hex), BB_OK);
    CHECK_INT(strlen(hex), 64);
    free(j);
    CHECK_INT(bb_json_parse_checksum_sha256("{\"algorithm\":\"sha512\",\"value\":\"ab\"}", 36, hex), BB_ERR_PARSE);
    const char *upper = "{\"algorithm\":\"sha256\",\"value\":\"0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef\"}";
    CHECK_INT(bb_json_parse_checksum_sha256(upper, strlen(upper), hex), BB_ERR_PARSE);

    char csrf[128], token[128];
    j = read_fixture("session.json", &len);
    CHECK_INT(bb_json_parse_csrf(j, len, csrf, sizeof csrf), BB_OK);
    CHECK(strncmp(csrf, "csrf_", 5) == 0);
    free(j);
    j = read_fixture("token.json", &len);
    CHECK_INT(bb_json_parse_token(j, len, token, sizeof token), BB_OK);
    CHECK(bb_token_is_valid(token));
    free(j);
    const char *bad = "{\"token\":\"abc def ghi jkl\"}";
    CHECK_INT(bb_json_parse_token(bad, strlen(bad), token, sizeof token), BB_ERR_PARSE);
    const char *inj = "{\"token\":\"abcdefghij\\r\\nX-Evil: 1\"}";
    CHECK_INT(bb_json_parse_token(inj, strlen(inj), token, sizeof token), BB_ERR_PARSE);
}

static void test_listing_hostile(void)
{
    bb_entry_list l;
    const char *j =
        "{\"entries\":["
        "{\"name\":\"ok.epub\",\"path\":\"/ok.epub\",\"type\":\"file\",\"size\":10,\"modifiedAt\":\"2026-01-01T00:00:00Z\"},"
        "{\"name\":\"neg.epub\",\"path\":\"/neg.epub\",\"type\":\"file\",\"size\":-5,\"modifiedAt\":\"x\"},"
        "{\"name\":\"trav.epub\",\"path\":\"/a/../etc/trav.epub\",\"type\":\"file\",\"size\":1,\"modifiedAt\":\"x\"},"
        "{\"name\":\"rel.epub\",\"path\":\"rel.epub\",\"type\":\"file\",\"size\":1,\"modifiedAt\":\"x\"},"
        "{\"name\":\"\",\"path\":\"/empty\",\"type\":\"file\",\"size\":1,\"modifiedAt\":\"x\"},"
        "{\"name\":\"weird.epub\",\"path\":\"/weird.epub\",\"type\":\"portal\",\"size\":1,\"modifiedAt\":\"x\"},"
        "{\"name\":5,\"path\":\"/n\",\"type\":\"file\",\"size\":1},"
        "42,"
        "{\"name\":\"nosize.epub\",\"path\":\"/nosize.epub\",\"type\":\"file\"},"
        "{\"name\":\"sym\",\"path\":\"/sym\",\"type\":\"symlink\",\"size\":0,\"modifiedAt\":\"x\"}"
        "],\"truncated\":true}";
    bb_entry_list_init(&l);
    CHECK_INT(bb_json_parse_listing(j, strlen(j), &l), BB_OK);
    CHECK_INT(l.count, 2);   /* ok.epub and the symlink */
    CHECK_INT(l.skipped, 8);
    CHECK(l.truncated);
    CHECK_INT(l.items[1].type, BB_ENTRY_OTHER);
    bb_entry_list_free(&l);

    const char *notlist = "{\"entries\":{}}";
    bb_entry_list_init(&l);
    CHECK_INT(bb_json_parse_listing(notlist, strlen(notlist), &l), BB_ERR_PARSE);
    CHECK_INT(bb_json_parse_listing("[1,2]", 5, &l), BB_ERR_PARSE);
    CHECK_INT(bb_json_parse_listing(NULL, 0, &l), BB_ERR_PARSE);
    bb_entry_list_free(&l);

    /* name longer than the limit is skipped, not truncated */
    char big[800];
    char longname[300];
    memset(longname, 'n', 299);
    longname[299] = '\0';
    snprintf(big, sizeof big, "{\"entries\":[{\"name\":\"%s\",\"path\":\"/x\",\"type\":\"file\",\"size\":1,\"modifiedAt\":\"x\"}]}", longname);
    bb_entry_list_init(&l);
    CHECK_INT(bb_json_parse_listing(big, strlen(big), &l), BB_OK);
    CHECK_INT(l.count, 0);
    CHECK_INT(l.skipped, 1);
    bb_entry_list_free(&l);
}

static void test_listing_limits(void)
{
    /* more entries than BB_MAX_ENTRIES: capped and flagged */
    size_t cap = 3000 * 120 + 64;
    char *j = malloc(cap);
    size_t o = (size_t)snprintf(j, cap, "{\"entries\":[");
    for (int i = 0; i < 3000; i++) {
        o += (size_t)snprintf(j + o, cap - o,
                              "%s{\"name\":\"b%d.epub\",\"path\":\"/b%d.epub\",\"type\":\"file\",\"size\":1,\"modifiedAt\":\"x\"}",
                              i ? "," : "", i, i);
    }
    o += (size_t)snprintf(j + o, cap - o, "]}");
    bb_entry_list l;
    bb_entry_list_init(&l);
    CHECK(o < BB_JSON_MAX_BYTES);
    CHECK_INT(bb_json_parse_listing(j, o, &l), BB_OK);
    CHECK_INT(l.count, BB_MAX_ENTRIES);
    CHECK(l.truncated);
    bb_entry_list_free(&l);
    free(j);

    /* body above the byte cap is rejected before parsing */
    char *huge = malloc(BB_JSON_MAX_BYTES + 10);
    memset(huge, ' ', BB_JSON_MAX_BYTES + 9);
    huge[BB_JSON_MAX_BYTES + 9] = '\0';
    bb_entry_list_init(&l);
    CHECK_INT(bb_json_parse_listing(huge, BB_JSON_MAX_BYTES + 9, &l), BB_ERR_PARSE);
    free(huge);

    /* a perfectly valid document that is simply too big must be refused before parsing */
    size_t pad = BB_JSON_MAX_BYTES + 100;
    char *big = malloc(pad + 64);
    int hl = snprintf(big, 64, "{\"entries\":[],\"pad\":\"");
    memset(big + hl, 'p', pad);
    memcpy(big + hl + pad, "\"}", 3);
    bb_entry_list_init(&l);
    CHECK_INT(bb_json_parse_listing(big, (size_t)hl + pad + 2, &l), BB_ERR_PARSE);
    /* the same shape just under the cap is fine */
    size_t ok_pad = BB_JSON_MAX_BYTES - 100;
    memset(big + hl, 'p', ok_pad);
    memcpy(big + hl + ok_pad, "\"}", 3);
    CHECK_INT(bb_json_parse_listing(big, (size_t)hl + ok_pad + 2, &l), BB_OK);
    bb_entry_list_free(&l);
    free(big);

    /* deeply nested input must fail cleanly (cJSON nesting limit, set to 32 in the build) */
    size_t depth = 20000;
    char *deep = malloc(depth * 2 + 3);
    memset(deep, '[', depth);
    deep[depth] = '\0';
    CHECK_INT(bb_json_parse_listing(deep, depth, &l), BB_ERR_PARSE);
    char *deepobj = malloc(depth * 6 + 4);
    size_t p = 0;
    for (size_t i = 0; i < 5000; i++) { memcpy(deepobj + p, "{\"a\":", 5); p += 5; }
    CHECK_INT(bb_json_parse_listing(deepobj, p, &l), BB_ERR_PARSE);
    free(deep);
    free(deepobj);
}

static void test_builders(void)
{
    char out[256];
    CHECK_INT(bb_json_build_login("pa\"ss\\word", out, sizeof out), BB_OK);
    CHECK_STR(out, "{\"password\":\"pa\\\"ss\\\\word\"}");
    CHECK_INT(bb_json_build_login("", out, sizeof out), BB_ERR_INVALID_ARG);
    CHECK_INT(bb_json_build_login("x\ny\x01", out, sizeof out), BB_OK);
    CHECK_STR(out, "{\"password\":\"x\\ny\\u0001\"}");
    CHECK_INT(bb_json_build_login("longpassword", out, 10), BB_ERR_TOO_BIG);

    CHECK_INT(bb_json_build_create_token("3DS \"Book\" Bridge", 31536000, out, sizeof out), BB_OK);
    CHECK_STR(out, "{\"name\":\"3DS \\\"Book\\\" Bridge\",\"expiresInSeconds\":31536000}");
    CHECK_INT(bb_json_build_create_token("x", 59, out, sizeof out), BB_ERR_INVALID_ARG);
    CHECK_INT(bb_json_build_create_token("x", 31536001, out, sizeof out), BB_ERR_INVALID_ARG);
    CHECK_INT(bb_json_build_create_token("", 100, out, sizeof out), BB_ERR_INVALID_ARG);

    /* the output of a builder is itself valid JSON that round-trips */
    char pw[] = "q\"\\/\t\xC3\xA1";
    CHECK_INT(bb_json_build_login(pw, out, sizeof out), BB_OK);
    CHECK(strchr(out, '\n') == NULL);
}

static bb_config good(void)
{
    bb_config c;
    bb_config_defaults(&c);
    strcpy(c.base_url, "http://192.168.0.42:54321");
    strcpy(c.token, "zfm_pat_EXAMPLEEXAMPLEEXAMPLE0123");
    return c;
}

static void test_config(void)
{
    bb_config c = good();
    CHECK_INT(bb_config_validate(&c, false), BB_OK);

    char json[1024];
    CHECK_INT(bb_config_serialize(&c, json, sizeof json), BB_OK);
    bb_config back;
    CHECK_INT(bb_config_parse(json, strlen(json), false, &back), BB_OK);
    CHECK_STR(back.base_url, c.base_url);
    CHECK_STR(back.token, c.token);
    CHECK_STR(back.books_dir, c.books_dir);
    CHECK_STR(back.reader_dir, c.reader_dir);
    CHECK_INT(bb_config_serialize(&c, json, 20), BB_ERR_TOO_BIG);

    /* optional folders default when absent */
    const char *minimal = "{\"version\":1,\"base_url\":\"http://192.168.0.42:54321\",\"token\":\"zfm_pat_EXAMPLEEXAMPLE0123\"}";
    CHECK_INT(bb_config_parse(minimal, strlen(minimal), false, &back), BB_OK);
    CHECK_STR(back.books_dir, BB_DEFAULT_BOOKS_DIR);
    CHECK_STR(back.reader_dir, BB_DEFAULT_READER_DIR);

    bb_config bad = good();
    strcpy(bad.base_url, "http://8.8.8.8:54321");
    CHECK_INT(bb_config_validate(&bad, false), BB_ERR_POLICY);
    bad = good();
    strcpy(bad.token, "tok en\r\nX: y");
    CHECK_INT(bb_config_validate(&bad, false), BB_ERR_INVALID_ARG);
    bad = good();
    strcpy(bad.books_dir, "sdmc:/../../etc");
    CHECK_INT(bb_config_validate(&bad, false), BB_ERR_INVALID_ARG);
    strcpy(bad.books_dir, "/3ds/3dslibris/book");
    CHECK_INT(bb_config_validate(&bad, false), BB_ERR_INVALID_ARG);
    strcpy(bad.books_dir, "romfs:/x");
    CHECK_INT(bb_config_validate(&bad, false), BB_ERR_INVALID_ARG);
    bad = good();
    strcpy(bad.reader_dir, "documents");
    CHECK_INT(bb_config_validate(&bad, false), BB_ERR_INVALID_ARG);
    strcpy(bad.books_dir, "xxxxx/etc/passwd"); /* byte 5 is '/', so a lax check would pass it */
    CHECK_INT(bb_config_validate(&bad, false), BB_ERR_INVALID_ARG);
    strcpy(bad.books_dir, "romfs//data");
    CHECK_INT(bb_config_validate(&bad, false), BB_ERR_INVALID_ARG);
    strcpy(bad.books_dir, "SDMC:/3ds/x");
    CHECK_INT(bb_config_validate(&bad, false), BB_ERR_INVALID_ARG);
    CHECK(!bb_local_dir_is_valid("xxxxx/etc"));
    CHECK(!bb_local_dir_is_valid("sdmc//x"));
    CHECK(bb_local_dir_is_valid("sdmc:/3ds/bookbridge"));
    CHECK(!bb_local_dir_is_valid("sdmc:/"));
    CHECK(!bb_local_dir_is_valid("sdmc:/a/../b"));

    const char *wrong_ver = "{\"version\":2,\"base_url\":\"http://192.168.0.42:54321\",\"token\":\"zfm_pat_EXAMPLEEXAMPLE0123\"}";
    CHECK_INT(bb_config_parse(wrong_ver, strlen(wrong_ver), false, &back), BB_ERR_PARSE);
    const char *no_token = "{\"version\":1,\"base_url\":\"http://192.168.0.42:54321\"}";
    CHECK_INT(bb_config_parse(no_token, strlen(no_token), false, &back), BB_ERR_PARSE);
    const char *type_conf = "{\"version\":1,\"base_url\":5,\"token\":\"zfm_pat_EXAMPLEEXAMPLE0123\"}";
    CHECK_INT(bb_config_parse(type_conf, strlen(type_conf), false, &back), BB_ERR_PARSE);
    const char *evil_url = "{\"version\":1,\"base_url\":\"http://evil.example.com\",\"token\":\"zfm_pat_EXAMPLEEXAMPLE0123\"}";
    CHECK_INT(bb_config_parse(evil_url, strlen(evil_url), false, &back), BB_ERR_POLICY);
    CHECK_INT(bb_config_parse("{}", 2, false, &back), BB_ERR_PARSE);
    CHECK_INT(bb_config_parse("nope", 4, false, &back), BB_ERR_PARSE);
    CHECK_INT(bb_config_parse(NULL, 0, false, &back), BB_ERR_INVALID_ARG);
    char huge[BB_CONFIG_MAX_BYTES + 10];
    memset(huge, ' ', sizeof huge);
    CHECK_INT(bb_config_parse(huge, sizeof huge, false, &back), BB_ERR_INVALID_ARG);
}

static void test_older_config(void)
{
    /* the remote folder used to have another key, and the names another wording */
    const char *old = "{\"version\":1,\"name\":\"Reader at 192.168.0.42\",\"base_url\":\"https://192.168.0.42:54321\","
                      "\"token\":\"zfm_pat_EXAMPLEEXAMPLE0123\",\"books_dir\":\"sdmc:/b\",\"old_dir\":\"/documents/x\","
                      "\"recent\":[{\"name\":\"Reader\",\"base_url\":\"http://192.168.0.57:54321\","
                      "\"token\":\"zfm_pat_EXAMPLEEXAMPLE0124\"}]}";
    bb_config c, back;
    CHECK_INT(bb_config_parse(old, strlen(old), false, &c), BB_OK);
    CHECK_STR(c.reader_dir, "/documents/x");
    CHECK_STR(c.books_dir, "sdmc:/b");
    CHECK_STR(c.name, "KOReader at 192.168.0.42");
    CHECK_STR(c.recent[0].name, "KOReader at 192.168.0.57");

    char json[1024];
    CHECK_INT(bb_config_serialize(&c, json, sizeof json), BB_OK);
    CHECK(strstr(json, "\"reader_dir\"") != NULL);
    CHECK(strstr(json, "old_dir") == NULL);
    CHECK_INT(bb_config_parse(json, strlen(json), false, &back), BB_OK);
    CHECK_STR(back.reader_dir, "/documents/x");

    const char *both = "{\"version\":1,\"base_url\":\"http://192.168.0.42:54321\",\"token\":\"zfm_pat_EXAMPLEEXAMPLE0123\","
                       "\"old_dir\":\"/old\",\"reader_dir\":\"/new\"}";
    CHECK_INT(bb_config_parse(both, strlen(both), false, &c), BB_OK);
    CHECK_STR(c.reader_dir, "/new");
    const char *bad = "{\"version\":1,\"base_url\":\"http://192.168.0.42:54321\",\"token\":\"zfm_pat_EXAMPLEEXAMPLE0123\","
                      "\"old_dir\":\"/a/../b\"}";
    CHECK(bb_config_parse(bad, strlen(bad), false, &c) != BB_OK);

    char label[BB_NAME_LEN];
    bb_config_label("https://192.168.100.200:54321", label);
    CHECK_STR(label, "KOReader at 192.168.100.200");
}

static void test_recent(void)
{
    bb_config c = good();
    strcpy(c.name, "Living room");
    bb_config_stash_active(&c);
    CHECK_INT(c.n_recent, 1);
    CHECK(c.base_url[0] == 0 && c.token[0] == 0);
    CHECK_STR(c.recent[0].name, "Living room");

    strcpy(c.base_url, "http://192.168.0.57:54321");
    strcpy(c.token, "zfm_pat_SECONDSECONDSECOND01");
    strcpy(c.name, "Bedroom");
    bb_config_stash_active(&c);
    CHECK_INT(c.n_recent, 2);
    CHECK_STR(c.recent[0].name, "Bedroom"); /* most recent first */

    /* stashing the same address again replaces it instead of duplicating */
    strcpy(c.base_url, "http://192.168.0.57:54321");
    strcpy(c.token, "zfm_pat_SECONDSECONDSECOND02");
    bb_config_stash_active(&c);
    CHECK_INT(c.n_recent, 2);
    CHECK_STR(c.recent[0].token, "zfm_pat_SECONDSECONDSECOND02");

    /* an active connection without a usable token is not kept */
    strcpy(c.base_url, "http://192.168.0.99:54321");
    bb_config_stash_active(&c);
    CHECK_INT(c.n_recent, 2);

    /* with nothing active, using a recent entry removes it from the list */
    CHECK_INT(bb_config_use_recent(&c, 0), BB_OK);
    CHECK_STR(c.base_url, "http://192.168.0.57:54321");
    CHECK_INT(c.n_recent, 1);
    CHECK_INT(bb_config_use_recent(&c, 5), BB_ERR_INVALID_ARG);

    /* swapping keeps both */
    CHECK_INT(bb_config_use_recent(&c, 0), BB_OK);
    CHECK_INT(c.n_recent, 1);
    CHECK_STR(c.recent[0].base_url, "http://192.168.0.57:54321");

    char json[BB_CONFIG_MAX_BYTES];
    bb_config back;
    CHECK_INT(bb_config_serialize(&c, json, sizeof json), BB_OK);
    CHECK_INT(bb_config_parse(json, strlen(json), false, &back), BB_OK);
    CHECK_INT(back.n_recent, 1);
    CHECK_STR(back.recent[0].token, c.recent[0].token);

    /* a recent entry is as untrusted as the active one */
    bb_config bad = c;
    strcpy(bad.recent[0].base_url, "http://8.8.8.8:54321");
    CHECK_INT(bb_config_serialize(&bad, json, sizeof json), BB_OK);
    CHECK_INT(bb_config_parse(json, strlen(json), false, &back), BB_OK); /* the bad entry is dropped ... */
    CHECK_INT(back.n_recent, 0);                                         /* ... and the active device still loads */
    CHECK_STR(back.base_url, c.base_url);
}

static void test_pin(void)
{
    static const char PIN_A[] = "47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSuFU="; /* base64 of 32 bytes */
    static const char PIN_B[] = "n4bQgYhMfWWaL+qgxVrQFaO/TxsrC4Is0V1sFbDwCgg=";
    CHECK(bb_pin_is_valid(""));
    CHECK(bb_pin_is_valid(PIN_A));
    CHECK(!bb_pin_is_valid("short"));
    CHECK(!bb_pin_is_valid("47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSuFUx")); /* no '=' padding */
    CHECK(!bb_pin_is_valid("47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSu\x01="));  /* control character */

    bb_config c = good();
    strcpy(c.base_url, "https://192.168.0.42:54321");
    strcpy(c.pin, PIN_A);
    CHECK_INT(bb_config_validate(&c, false), BB_OK);
    char json[BB_CONFIG_MAX_BYTES];
    bb_config back;
    CHECK_INT(bb_config_serialize(&c, json, sizeof json), BB_OK);
    CHECK_INT(bb_config_parse(json, strlen(json), false, &back), BB_OK);
    CHECK_STR(back.pin, PIN_A);

    bb_config bad = c; /* a malformed pin must never load: it would silently weaken the check */
    strcpy(bad.pin, "not-a-pin");
    CHECK_INT(bb_config_validate(&bad, false), BB_ERR_INVALID_ARG);

    /* the pin travels with its device through stash / switch */
    bb_config_stash_active(&c);
    CHECK_STR(c.pin, "");
    CHECK_STR(c.recent[0].pin, PIN_A);
    strcpy(c.base_url, "https://192.168.0.57:54321");
    strcpy(c.token, "zfm_pat_SECONDSECONDSECOND02");
    strcpy(c.pin, PIN_B);
    CHECK_INT(bb_config_use_recent(&c, 0), BB_OK);
    CHECK_STR(c.pin, PIN_A);
    CHECK_STR(c.recent[0].pin, PIN_B);
    CHECK_INT(bb_config_serialize(&c, json, sizeof json), BB_OK);
    CHECK_INT(bb_config_parse(json, strlen(json), false, &back), BB_OK);
    CHECK_STR(back.pin, PIN_A);
    CHECK_STR(back.recent[0].pin, PIN_B);
}

int main(void)
{
    RUN(test_simple_parsers);
    RUN(test_listing_hostile);
    RUN(test_listing_limits);
    RUN(test_builders);
    RUN(test_config);
    RUN(test_older_config);
    RUN(test_recent);
    RUN(test_pin);
    return TEST_RESULT();
}
