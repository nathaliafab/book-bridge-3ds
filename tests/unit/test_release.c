#include "minitest.h"

#include "release.h"

#define SHA "de537f3eacf4ff334d571bffa2f337f58783333e690fc92d2fc11c2527ecd2c8"

static bool valid(const char *s)
{
    bb_version v;
    return bb_version_parse(s, &v);
}

static int cmp(const char *a, const char *b)
{
    bb_version x = {0, 0, 0}, y = {0, 0, 0};
    CHECK(bb_version_parse(a, &x));
    CHECK(bb_version_parse(b, &y));
    return bb_version_cmp(x, y);
}

static void test_versions(void)
{
    CHECK_INT(cmp("1.0.1", "v1.0.1"), 0);
    CHECK(cmp("1.1.0", "1.0.1") > 0);
    CHECK(cmp("1.0.1", "1.1.0") < 0);
    CHECK(cmp("1.10.0", "1.9.0") > 0);
    CHECK(cmp("2.0.0", "1.63.15") > 0);
    CHECK(valid("63.63.15"));
    CHECK(!valid("64.0.0"));
    CHECK(!valid("1.64.0"));
    CHECK(!valid("1.0.16"));
    CHECK(!valid("99999999999999999999.0.0"));
    CHECK(!valid(NULL));
    CHECK(!valid(""));
    CHECK(!valid("v"));
    CHECK(!valid("1.0"));
    CHECK(!valid("1.0."));
    CHECK(!valid("1.0.1.2"));
    CHECK(!valid("1.0.1-beta"));
    CHECK(!valid(" 1.0.1"));
    CHECK(!valid("1.-1.0"));
    CHECK(!valid("vv1.0.1"));
}

static bb_status parse(const char *tag, const char *name, const char *size, const char *digest, bb_release *r)
{
    char j[512];
    int n = snprintf(j, sizeof j, "{\"tag_name\":\"%s\",\"assets\":[{\"name\":\"%s\",\"size\":%s,\"digest\":\"%s\"}]}",
                     tag, name, size, digest);
    return bb_release_parse(j, (size_t)n, r);
}

static void test_real_answer(void)
{
    size_t len;
    char *j = read_fixture("release_latest.json", &len);
    bb_release r;
    CHECK_INT(bb_release_parse(j, len, &r), BB_OK);
    CHECK_INT(r.version.major, 1);
    CHECK_INT(r.version.minor, 0);
    CHECK_INT(r.version.micro, 1);
    CHECK_INT(r.size, 1062336);
    CHECK_STR(r.sha256, SHA);
    CHECK_STR(r.url, "https://github.com/nathaliafab/book-bridge-3ds/releases/download/v1.0.1/bookbridge.cia");
    CHECK_INT(bb_release_parse(j, len / 2, &r), BB_ERR_PARSE);
    free(j);
}

static void test_bad_answers(void)
{
    bb_release r;
    CHECK_INT(parse("v1.1.0", "bookbridge.cia", "100", "sha256:" SHA, &r), BB_OK);
    CHECK_INT(parse("nightly", "bookbridge.cia", "100", "sha256:" SHA, &r), BB_ERR_PARSE);
    CHECK_INT(parse("v1.1.0", "bookbridge.3dsx", "100", "sha256:" SHA, &r), BB_ERR_PARSE);
    CHECK_INT(parse("v1.1.0", "bookbridge.cia", "0", "sha256:" SHA, &r), BB_ERR_PARSE);
    CHECK_INT(parse("v1.1.0", "bookbridge.cia", "-5", "sha256:" SHA, &r), BB_ERR_PARSE);
    CHECK_INT(parse("v1.1.0", "bookbridge.cia", "1.5", "sha256:" SHA, &r), BB_ERR_PARSE);
    CHECK_INT(parse("v1.1.0", "bookbridge.cia", "33554433", "sha256:" SHA, &r), BB_ERR_PARSE);
    CHECK_INT(parse("v1.1.0", "bookbridge.cia", "\"100\"", "sha256:" SHA, &r), BB_ERR_PARSE);
    CHECK_INT(parse("v1.1.0", "bookbridge.cia", "100", SHA, &r), BB_ERR_PARSE);
    CHECK_INT(parse("v1.1.0", "bookbridge.cia", "100", "sha256:abcd", &r), BB_ERR_PARSE);
    CHECK_INT(parse("v1.1.0", "bookbridge.cia", "100", "sha256:" SHA "0", &r), BB_ERR_PARSE);
    CHECK_INT(bb_release_parse("{\"message\":\"Not Found\"}", 23, &r), BB_ERR_PARSE);
    CHECK_INT(bb_release_parse("[]", 2, &r), BB_ERR_PARSE);
    CHECK_INT(bb_release_parse("", 0, &r), BB_ERR_PARSE);
}

int main(void)
{
    RUN(test_versions);
    RUN(test_real_answer);
    RUN(test_bad_answers);
    return TEST_RESULT();
}
