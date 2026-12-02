/* Tests: reading progress between KOReader metadata and 3DSlibris (progress.c). */
#include "minitest.h"

#include "fakes.h"
#include "progress.h"

static const char KR_LUA[] =
    "-- /mnt/us/documents/x.sdr/metadata.epub.lua\n"
    "return {\n"
    "    [\"annotations\"] = {},\n"
    "    [\"doc_props\"] = {\n"
    "        [\"authors\"] = \"Freida McFadden\",\n"
    "        [\"title\"] = \"A empregada\",\n"
    "    },\n"
    "    [\"last_xpointer\"] = \"/body/DocFragment[15]/body/div[2]/p[1]/text().0\",\n"
    "    [\"percent_finished\"] = 0.13419913419913,\n"
    "    [\"summary\"] = {\n"
    "        [\"status\"] = \"reading\",\n"
    "    },\n"
    "}\n";

static void test_kr(void)
{
    bb_kr_meta m;
    CHECK_INT(bb_kr_parse(KR_LUA, sizeof KR_LUA - 1, &m), BB_OK);
    CHECK(m.percent > 0.1341 && m.percent < 0.1342);
    CHECK_STR(m.title, "A empregada");

    CHECK_INT(bb_kr_parse("return {}", 9, &m), BB_ERR_PARSE);
    const char *bad = "return { [\"percent_finished\"] = 7, }";
    CHECK_INT(bb_kr_parse(bad, strlen(bad), &m), BB_ERR_PARSE); /* out of range */
    const char *esc = "[\"doc_props\"] = { [\"title\"] = \"Say \\\"hi\\\"\", } [\"percent_finished\"] = 1,";
    CHECK_INT(bb_kr_parse(esc, strlen(esc), &m), BB_OK);
    CHECK_STR(m.title, "Say \"hi\"");
    CHECK(m.percent == 1.0);

    char out[512];
    size_t n = bb_kr_build(out, sizeof out, 0.25);
    CHECK(n > 0);
    CHECK_INT(bb_kr_parse(out, n, &m), BB_OK);
    CHECK(m.percent > 0.2499 && m.percent < 0.2501);
    CHECK(strstr(out, "\"reading\"") != NULL);
    n = bb_kr_build(out, sizeof out, 1.0);
    CHECK(strstr(out, "\"complete\"") != NULL);
    CHECK_INT(bb_kr_build(out, 10, 0.5), 0); /* does not fit */

    char p[300];
    CHECK_INT(bb_kr_meta_path("/documents/Books/Title.EPUB", p, sizeof p), BB_OK);
    CHECK_STR(p, "/documents/Books/Title.sdr/metadata.epub.lua");
    CHECK(bb_kr_meta_path("/documents/Books/NoExt", p, sizeof p) != BB_OK);
}

static void test_pages(void)
{
    CHECK_INT(bb_progress_to_page(0.13419913419913, 735), 99);
    CHECK_INT(bb_progress_to_page(0.0, 735), 1);
    CHECK_INT(bb_progress_to_page(1.0, 735), 735);
    CHECK_INT(bb_progress_to_page(2.0, 735), 735);
    CHECK_INT(bb_progress_to_page(0.5, 0), 1);
    double f = bb_progress_from_page(84, 735);
    CHECK(f > 0.1142 && f < 0.1144);
    CHECK(bb_progress_from_page(900, 735) == 1.0);
    CHECK(bb_progress_from_page(5, 0) == 0.0);
}

static void put_le(uint8_t *p, uint64_t v, int bytes)
{
    for (int i = 0; i < bytes; i++) p[i] = (uint8_t)(v >> (8 * i));
}

/* A v25 page cache: 32-byte header, a fake body, and an index that ends with u16 length + title. */
static size_t make_v25(uint8_t *buf, uint32_t pages, const char *title)
{
    size_t body = 100, tl = strlen(title);
    uint8_t index[200];
    size_t ilen = 0;
    memset(index, 0xAB, 50);
    ilen = 50;
    put_le(index + ilen, tl, 2);
    memcpy(index + ilen + 2, title, tl);
    ilen += 2 + tl + 10;
    memset(buf, 0, 32 + body + ilen);
    memcpy(buf, "GCPE", 4);
    put_le(buf + 4, 25, 2);
    put_le(buf + 8, pages, 4);
    put_le(buf + 12, 157, 4);
    put_le(buf + 16, 32 + body, 8);
    put_le(buf + 24, ilen, 4);
    memset(buf + 32, 0x5A, body);
    memcpy(buf + 32 + body, index, ilen);
    return 32 + body + ilen;
}

static void test_epc(void)
{
    memfs m;
    memset(&m, 0, sizeof m);
    bb_fs fs = memfs_as_fs(&m);
    uint8_t buf[512];
    uint32_t pages = 0;

    size_t n = make_v25(buf, 735, "A empregada");
    mem_put(&m, "sdmc:/c/a.epc", buf, n);
    CHECK_INT(bb_dsl_epc_probe(&fs, "sdmc:/c/a.epc", "A empregada", &pages, NULL), BB_OK);
    CHECK_INT(pages, 735);
    CHECK_INT(bb_dsl_epc_probe(&fs, "sdmc:/c/a.epc", "Encontro com Rama", &pages, NULL), BB_ERR_NOT_FOUND);
    CHECK_INT(bb_dsl_epc_probe(&fs, "sdmc:/c/a.epc", "", &pages, NULL), BB_ERR_NOT_FOUND);

    /* index size that does not reach the end of the file: not trusted */
    buf[24] ^= 1;
    mem_put(&m, "sdmc:/c/bad.epc", buf, n);
    CHECK_INT(bb_dsl_epc_probe(&fs, "sdmc:/c/bad.epc", "A empregada", &pages, NULL), BB_ERR_NOT_FOUND);

    /* old layout: the title follows the header, its length is at offset 6 */
    uint8_t old[64];
    memset(old, 0, sizeof old);
    memcpy(old, "GCPE", 4);
    put_le(old + 4, 22, 2);
    put_le(old + 6, 11, 2);
    put_le(old + 8, 341, 4);
    memcpy(old + 32, "A empregada", 11);
    mem_put(&m, "sdmc:/c/old.epc", old, 43);
    CHECK_INT(bb_dsl_epc_probe(&fs, "sdmc:/c/old.epc", "A empregada", &pages, NULL), BB_OK);
    CHECK_INT(pages, 341);
    uint32_t ver = 0;
    CHECK_INT(bb_dsl_epc_probe(&fs, "sdmc:/c/old.epc", "A empregada", &pages, &ver), BB_OK);
    CHECK_INT(ver, 22); /* the caller prefers 25 over such leftovers */
    CHECK_INT(bb_dsl_epc_probe(&fs, "sdmc:/c/a.epc", "A empregada", &pages, &ver), BB_OK);
    CHECK_INT(ver, 25);
    CHECK_INT(bb_dsl_epc_probe(&fs, "sdmc:/c/old.epc", "A empregadX", &pages, NULL), BB_ERR_NOT_FOUND);

    mem_put(&m, "sdmc:/c/junk.epc", "not a cache at all, just text.....", 34);
    CHECK_INT(bb_dsl_epc_probe(&fs, "sdmc:/c/junk.epc", "A empregada", &pages, NULL), BB_ERR_NOT_FOUND);
    CHECK_INT(bb_dsl_epc_probe(&fs, "sdmc:/c/missing.epc", "A empregada", &pages, NULL), BB_ERR_IO);
    CHECK_INT(m.open_handles, 0);
    mem_free_all(&m);
}

static void test_starts(void)
{
    memfs m;
    memset(&m, 0, sizeof m);
    bb_fs fs = memfs_as_fs(&m);
    /* 4 pages with 100, 10, 400, 90 words: a short second page (a chapter break) */
    static const unsigned words[4] = {100, 10, 400, 90};
    uint8_t buf[600];
    memset(buf, 0, sizeof buf);
    size_t body = 20, ilen = 4 * 22 + 8;
    memcpy(buf, "GCPE", 4);
    put_le(buf + 4, 25, 2);
    put_le(buf + 8, 4, 4);
    put_le(buf + 16, 32 + body, 8);
    put_le(buf + 24, ilen, 4);
    for (int p = 0; p < 4; p++) put_le(buf + 32 + body + (size_t)p * 22 + 8, words[p], 2);
    mem_put(&m, "sdmc:/c/w.epc", buf, 32 + body + ilen);

    uint32_t *st = NULL, pages = 0;
    CHECK_INT(bb_dsl_epc_starts(&fs, "sdmc:/c/w.epc", &st, &pages), BB_OK);
    CHECK_INT(pages, 4);
    CHECK_INT(st[0], 0);
    CHECK_INT(st[1], 100);
    CHECK_INT(st[2], 110);
    CHECK_INT(st[3], 510);
    CHECK_INT(st[4], 600);
    /* 50% of 600 words = word 300: inside page 3 (starts at 110), not page 2 as a plain page count says */
    CHECK_INT(bb_progress_to_page_w(0.5, st, pages), 3);
    CHECK_INT(bb_progress_to_page(0.5, 4), 2);
    CHECK_INT(bb_progress_to_page_w(0.0, st, pages), 1);
    CHECK_INT(bb_progress_to_page_w(1.0, st, pages), 4);
    CHECK_INT(bb_progress_to_page_w(0.16, st, pages), 1);  /* word 96 */
    CHECK_INT(bb_progress_to_page_w(0.17, st, pages), 2);  /* word 102 */
    CHECK(bb_progress_from_page_w(3, st, pages) > 0.18 && bb_progress_from_page_w(3, st, pages) < 0.19); /* 110/600 */
    CHECK(bb_progress_from_page_w(1, st, pages) == 0.0);
    /* round trip: the page we get for a position maps back to a position at or before it */
    for (int p = 1; p <= 4; p++) {
        double pc = bb_progress_from_page_w((uint32_t)p, st, pages);
        CHECK_INT(bb_progress_to_page_w(pc, st, pages), p);
    }
    free(st);

    /* older formats have no per-page word counts */
    uint8_t old[64];
    memset(old, 0, sizeof old);
    memcpy(old, "GCPE", 4);
    put_le(old + 4, 22, 2);
    put_le(old + 8, 341, 4);
    mem_put(&m, "sdmc:/c/old.epc", old, 43);
    CHECK_INT(bb_dsl_epc_starts(&fs, "sdmc:/c/old.epc", &st, &pages), BB_ERR_NOT_FOUND);
    CHECK_INT(bb_dsl_epc_starts(&fs, "sdmc:/c/none.epc", &st, &pages), BB_ERR_IO);
    CHECK_INT(m.open_handles, 0);
    mem_free_all(&m);
}

static void test_manifest(void)
{
    const char *mf =
        "a_45a3.cvr\tA empregada\tsdmc:/3ds/3dslibris/book/books/A empregada -- x.epub\n"
        "r_fde0.cvr\tEncontro com Rama\tsdmc:/3ds/3dslibris/book/Encontro.epub\r\n";
    char t[64];
    CHECK_INT(bb_dsl_manifest_title(mf, strlen(mf), "sdmc:/3ds/3dslibris/book/books/A empregada -- x.epub", t, sizeof t), BB_OK);
    CHECK_STR(t, "A empregada");
    CHECK_INT(bb_dsl_manifest_title(mf, strlen(mf), "sdmc:/3ds/3dslibris/book/Encontro.epub", t, sizeof t), BB_OK);
    CHECK_STR(t, "Encontro com Rama");
    /* same file name, other folder: still found (3DSlibris may list it under another base path) */
    CHECK_INT(bb_dsl_manifest_title(mf, strlen(mf), "sdmc:/config/3dslibris/book/Encontro.epub", t, sizeof t), BB_OK);
    CHECK_INT(bb_dsl_manifest_title(mf, strlen(mf), "sdmc:/x/Other.epub", t, sizeof t), BB_ERR_NOT_FOUND);
}

static const char XML[] =
    "<dslibris format=\"2\">\n"
    "<option swapshoulder=\"0\" />\n"
    "\t<books reopen=\"0\">\n"
    "\t\t<book file=\"A empregada.epub\" folder=\"sdmc:/3ds/3dslibris/book/books\" page=\"84\" lastOpened=\"1\">\n"
    "\t\t\t<bookmark page=\"24\" word=\"0\" />\n"
    "\t\t</book>\n"
    "\t\t<book file=\"QuickStart.txt\" folder=\"sdmc:/3ds/3dslibris/book\" publisherHorizontalMargins=\"-1\">\n"
    "\t\t</book>\n"
    "\t\t<book file=\"Tom &amp; Jerry.epub\" folder=\"sdmc:/3ds/3dslibris/book\" page=\"7\"/>\n"
    "\t</books>\n"
    "</dslibris>\n";

static void test_xml(void)
{
    const char *f = "A empregada.epub", *d = "sdmc:/3ds/3dslibris/book/books";
    uint32_t page = 99;
    CHECK_INT(bb_dsl_xml_get_page(XML, sizeof XML - 1, f, d, &page), BB_OK);
    CHECK_INT(page, 84);
    CHECK_INT(bb_dsl_xml_get_page(XML, sizeof XML - 1, f, "sdmc:/other", &page), BB_ERR_NOT_FOUND);
    CHECK_INT(bb_dsl_xml_get_page(XML, sizeof XML - 1, "QuickStart.txt", "sdmc:/3ds/3dslibris/book", &page), BB_OK);
    CHECK_INT(page, 0); /* entry without a page */
    CHECK_INT(bb_dsl_xml_get_page(XML, sizeof XML - 1, "Tom & Jerry.epub", "sdmc:/3ds/3dslibris/book", &page), BB_OK);
    CHECK_INT(page, 7);

    char *out = NULL;
    size_t n = 0;
    CHECK_INT(bb_dsl_xml_set_page(XML, sizeof XML - 1, f, d, 100, &out, &n), BB_OK);
    CHECK(strstr(out, "page=\"100\" lastOpened") != NULL);
    CHECK(strstr(out, "<bookmark page=\"24\"") != NULL); /* bookmarks untouched */
    CHECK_INT(n, strlen(out));
    CHECK_INT(bb_dsl_xml_get_page(out, n, f, d, &page), BB_OK);
    CHECK_INT(page, 100);
    free(out);

    CHECK_INT(bb_dsl_xml_set_page(XML, sizeof XML - 1, "QuickStart.txt", "sdmc:/3ds/3dslibris/book", 3, &out, &n), BB_OK);
    CHECK(strstr(out, "publisherHorizontalMargins=\"-1\" page=\"3\">") != NULL);
    free(out);

    CHECK_INT(bb_dsl_xml_set_page(XML, sizeof XML - 1, "Tom & Jerry.epub", "sdmc:/3ds/3dslibris/book", 8, &out, &n), BB_OK);
    CHECK(strstr(out, "page=\"8\"/>") != NULL); /* self-closing tag keeps its slash */
    free(out);

    /* a book 3DSlibris has not listed yet gets a new entry, with names escaped */
    CHECK_INT(bb_dsl_xml_set_page(XML, sizeof XML - 1, "New \"book\" & co.epub", d, 42, &out, &n), BB_OK);
    CHECK(strstr(out, "file=\"New &quot;book&quot; &amp; co.epub\"") != NULL);
    CHECK_INT(bb_dsl_xml_get_page(out, n, "New \"book\" & co.epub", d, &page), BB_OK);
    CHECK_INT(page, 42);
    CHECK_INT(bb_dsl_xml_get_page(out, n, f, d, &page), BB_OK); /* the rest is still there */
    CHECK_INT(page, 84);
    free(out);

    CHECK_INT(bb_dsl_xml_set_page("<dslibris></dslibris>", 21, f, d, 5, &out, &n), BB_ERR_PARSE);
    CHECK_INT(bb_dsl_xml_set_page(XML, sizeof XML - 1, f, d, 0, &out, &n), BB_ERR_INVALID_ARG);
}

static void test_patch(void)
{
    char *out = NULL;
    size_t n = 0;
    CHECK_INT(bb_kr_patch(KR_LUA, sizeof KR_LUA - 1, 0.5, &out, &n), BB_OK);
    CHECK(strstr(out, "last_xpointer") == NULL);                 /* would win over the percentage */
    CHECK(strstr(out, "[\"percent_finished\"] = 0.500000,") != NULL);
    CHECK(strstr(out, "[\"last_percent\"] = 0.500000,") != NULL); /* added */
    CHECK(strstr(out, "[\"title\"] = \"A empregada\"") != NULL);  /* everything else stays */
    CHECK(strstr(out, "[\"status\"] = \"reading\"") != NULL);
    CHECK_INT(n, strlen(out));
    bb_kr_meta m;
    CHECK_INT(bb_kr_parse(out, n, &m), BB_OK);
    CHECK(m.percent == 0.5);
    char *again = NULL;
    size_t n2 = 0;
    CHECK_INT(bb_kr_patch(out, n, 0.75, &again, &n2), BB_OK); /* patching twice replaces, not duplicates */
    CHECK(strstr(again, "0.750000") != NULL && strstr(again, "0.500000") == NULL);
    free(again);
    free(out);

    /* no percent_finished yet: added after the opening brace */
    const char *bare = "return {\n    [\"summary\"] = {},\n}\n";
    CHECK_INT(bb_kr_patch(bare, strlen(bare), 0.25, &out, &n), BB_OK);
    CHECK_INT(bb_kr_parse(out, n, &m), BB_OK);
    free(out);
    CHECK_INT(bb_kr_patch("nothing here", 12, 0.25, &out, &n), BB_ERR_PARSE);
}

static char g_put[2048];
static char g_put_hdr[320];
static bool g_have_file;
static const char *g_file;

static bb_http_result h_kr(fake_http *fh, const bb_http_request *req)
{
    (void)fh;
    if (strcmp(req->method, "GET") == 0) {
        if (!g_have_file) return fake_reply(req, 404, "", 0, 16);
        return fake_reply(req, 200, g_file, strlen(g_file), 64);
    }
    size_t got = 0, n;
    uint8_t chunk[64];
    while ((n = req->body_read(chunk, sizeof chunk, req->body_ctx)) > 0 && n != (size_t)-1 &&
           got + n < sizeof g_put) {
        memcpy(g_put + got, chunk, n);
        got += n;
    }
    g_put[got] = '\0';
    g_put_hdr[0] = '\0';
    if (req->n_headers) snprintf(g_put_hdr, sizeof g_put_hdr, "%s", req->headers[0]);
    return fake_reply(req, 201, "", 0, 16);
}

static void test_kr_write(void)
{
    fake_http fh;
    fake_init(&fh, h_kr);
    bb_api api;
    CHECK_INT(bb_api_init(&api, &fh.t, "http://192.168.0.42:54321", "zfm_pat_EXAMPLEEXAMPLEEXAMPLE0123", false), BB_OK);
    const char *mp = "/documents/T.sdr/metadata.epub.lua";

    g_have_file = false; /* no metadata yet: a minimal one is created, never overwriting */
    CHECK_INT(bb_kr_write(&api, mp, 0.4), BB_OK);
    CHECK(strstr(g_put, "percent_finished") != NULL);
    CHECK_STR(g_put_hdr, "If-None-Match: *");

    g_have_file = true; /* existing metadata: patched and replaced, highlights kept */
    g_file = KR_LUA;
    CHECK_INT(bb_kr_write(&api, mp, 0.9), BB_OK);
    CHECK(strstr(g_put, "0.900000") != NULL);
    CHECK(strstr(g_put, "A empregada") != NULL);
    CHECK(strstr(g_put, "last_xpointer") == NULL);
    CHECK_STR(g_put_hdr, ""); /* overwrite allowed: no If-None-Match */

    bb_kr_meta m;
    CHECK_INT(bb_kr_fetch(&api, mp, &m), BB_OK);
    CHECK(m.percent > 0.134 && m.percent < 0.135);
    g_have_file = false;
    CHECK_INT(bb_kr_fetch(&api, mp, &m), BB_ERR_NOT_FOUND);
}

static void test_files(void)
{
    memfs m;
    memset(&m, 0, sizeof m);
    bb_fs fs = memfs_as_fs(&m);
    CHECK_INT(bb_progress_write_file(&fs, "sdmc:/x/a.xml", "hello", 5), BB_OK);
    CHECK_INT(bb_progress_write_file(&fs, "sdmc:/x/a.xml", "second", 6), BB_OK); /* replaces */
    char *d = NULL;
    size_t n = 0;
    CHECK_INT(bb_progress_read_file(&fs, "sdmc:/x/a.xml", 100, &d, &n), BB_OK);
    CHECK_STR(d, "second");
    CHECK_INT(n, 6);
    free(d);
    CHECK_INT(bb_progress_read_file(&fs, "sdmc:/x/a.xml", 3, &d, &n), BB_ERR_TOO_BIG);
    CHECK_INT(bb_progress_read_file(&fs, "sdmc:/x/none", 100, &d, &n), BB_ERR_NOT_FOUND);
    CHECK(!fs.exists(fs.ctx, "sdmc:/x/a.xml.tmp"));
    CHECK_INT(m.open_handles, 0);
    mem_free_all(&m);
}

int main(void)
{
    RUN(test_kr);
    RUN(test_pages);
    RUN(test_epc);
    RUN(test_starts);
    RUN(test_manifest);
    RUN(test_xml);
    RUN(test_files);
    RUN(test_patch);
    RUN(test_kr_write);
    return TEST_RESULT();
}
