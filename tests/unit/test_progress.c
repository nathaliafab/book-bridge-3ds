/* Tests: reading progress between KOReader metadata and 3DSlibris (progress.c). */
#include "minitest.h"

#include "fakes.h"
#include "filename.h"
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
    size_t n = bb_kr_build(out, sizeof out, ((bb_kr_pos){0.25, 0}));
    CHECK(n > 0);
    CHECK_INT(bb_kr_parse(out, n, &m), BB_OK);
    CHECK(m.percent > 0.2499 && m.percent < 0.2501);
    CHECK(strstr(out, "\"reading\"") != NULL);
    n = bb_kr_build(out, sizeof out, ((bb_kr_pos){1.0, 0}));
    CHECK(strstr(out, "\"complete\"") != NULL);
    CHECK_INT(bb_kr_build(out, 10, ((bb_kr_pos){0.5, 0})), 0); /* does not fit */

    char p[300];
    CHECK_INT(bb_kr_meta_path("/documents/Books/Title.EPUB", p, sizeof p), BB_OK);
    CHECK_STR(p, "/documents/Books/Title.sdr/metadata.EPUB.lua");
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
    bb_dsl_pos pos;
    CHECK_INT(bb_dsl_xml_get_pos(XML, sizeof XML - 1, f, d, &pos), BB_OK);
    CHECK_INT(pos.page, 84);
    CHECK_INT(pos.pages, 0);
    CHECK_INT(pos.max_bookmark, 24);
    CHECK_INT(bb_dsl_xml_get_pos(XML, sizeof XML - 1, f, "sdmc:/other", &pos), BB_ERR_NOT_FOUND);
    CHECK_INT(bb_dsl_xml_get_pos(XML, sizeof XML - 1, "QuickStart.txt", "sdmc:/3ds/3dslibris/book", &pos), BB_OK);
    CHECK_INT(pos.page, 0); /* entry without a page */
    CHECK_INT(bb_dsl_xml_get_pos(XML, sizeof XML - 1, "Tom & Jerry.epub", "sdmc:/3ds/3dslibris/book", &pos), BB_OK);
    CHECK_INT(pos.page, 7);

    char *out = NULL;
    size_t n = 0;
    CHECK_INT(bb_dsl_xml_set_pos(XML, sizeof XML - 1, f, d, 100, 0, &out, &n), BB_OK);
    CHECK(strstr(out, "page=\"100\" lastOpened") != NULL);
    CHECK(strstr(out, "<bookmark page=\"24\"") != NULL); /* bookmarks untouched */
    CHECK_INT(n, strlen(out));
    CHECK_INT(bb_dsl_xml_get_pos(out, n, f, d, &pos), BB_OK);
    CHECK_INT(pos.page, 100);
    free(out);

    CHECK_INT(bb_dsl_xml_set_pos(XML, sizeof XML - 1, "QuickStart.txt", "sdmc:/3ds/3dslibris/book", 3, 0, &out, &n), BB_OK);
    CHECK(strstr(out, "publisherHorizontalMargins=\"-1\" page=\"3\">") != NULL);
    free(out);

    CHECK_INT(bb_dsl_xml_set_pos(XML, sizeof XML - 1, "Tom & Jerry.epub", "sdmc:/3ds/3dslibris/book", 8, 0, &out, &n), BB_OK);
    CHECK(strstr(out, "page=\"8\"/>") != NULL); /* self-closing tag keeps its slash */
    free(out);

    /* a book 3DSlibris has not listed yet gets a new entry, with names escaped */
    CHECK_INT(bb_dsl_xml_set_pos(XML, sizeof XML - 1, "New \"book\" & co.epub", d, 42, 0, &out, &n), BB_OK);
    CHECK(strstr(out, "file=\"New &quot;book&quot; &amp; co.epub\"") != NULL);
    CHECK_INT(bb_dsl_xml_get_pos(out, n, "New \"book\" & co.epub", d, &pos), BB_OK);
    CHECK_INT(pos.page, 42);
    CHECK_INT(bb_dsl_xml_get_pos(out, n, f, d, &pos), BB_OK); /* the rest is still there */
    CHECK_INT(pos.page, 84);
    free(out);

    CHECK_INT(bb_dsl_xml_set_pos("<dslibris></dslibris>", 21, f, d, 5, 0, &out, &n), BB_ERR_PARSE);
    CHECK_INT(bb_dsl_xml_set_pos(XML, sizeof XML - 1, f, d, 0, 0, &out, &n), BB_ERR_INVALID_ARG);
}

static const char DIR3[] = "sdmc:/3ds/3dslibris/book";

/* 3DSlibris reopening a text book whose layout now has now_pages pages. */
static uint32_t dsl_reopen(const bb_dsl_pos *p, uint32_t now_pages)
{
    if (p->pages == 0 || p->page > p->pages || p->max_bookmark > p->pages) return p->page > now_pages ? now_pages : p->page;
    if (p->pages == 1) return 1;
    return 1 + (uint32_t)((double)(p->page - 1) * (now_pages - 1) / (p->pages - 1) + 0.5);
}

static const char XML_TOTALS[] =
    "<dslibris format=\"2\">\n"
    "\t<books reopen=\"0\">\n"
    "\t\t<book file=\"Read.mobi\" folder=\"sdmc:/3ds/3dslibris/book\" page=\"51\" pages=\"201\">\n"
    "\t\t\t<bookmark page=\"150\" word=\"0\" />\n"
    "\t\t</book>\n"
    "\t\t<book file=\"Old.fb2\" folder=\"sdmc:/3ds/3dslibris/book\" page=\"51\">\n"
    "\t\t\t<bookmark page=\"60\" />\n"
    "\t\t</book>\n"
    "\t\t<book file=\"Stale.rtf\" folder=\"sdmc:/3ds/3dslibris/book\" page=\"51\" pages=\"20\"/>\n"
    "\t\t<book file=\"Comic.cbz\" folder=\"sdmc:/3ds/3dslibris/book\" page=\"12\"/>\n"
    "\t</books>\n"
    "</dslibris>\n";

static void test_xml_totals(void)
{
    bb_dsl_pos p;
    double pct = -1;
    CHECK_INT(bb_dsl_xml_get_pos(XML_TOTALS, sizeof XML_TOTALS - 1, "Read.mobi", DIR3, &p), BB_OK);
    CHECK_INT(p.page, 51);
    CHECK_INT(p.pages, 201);
    CHECK_INT(p.max_bookmark, 150);
    CHECK(bb_dsl_pos_percent(&p, &pct) && pct > 0.24 && pct < 0.26);
    CHECK_INT(bb_dsl_xml_get_pos(XML_TOTALS, sizeof XML_TOTALS - 1, "Old.fb2", DIR3, &p), BB_OK);
    CHECK_INT(p.max_bookmark, 60); /* its own bookmarks only */
    CHECK(!bb_dsl_pos_percent(&p, &pct));
    CHECK_INT(bb_dsl_xml_get_pos(XML_TOTALS, sizeof XML_TOTALS - 1, "Stale.rtf", DIR3, &p), BB_OK);
    CHECK(!bb_dsl_pos_percent(&p, &pct)); /* page beyond the total */
    CHECK_INT(bb_dsl_xml_get_pos(XML_TOTALS, sizeof XML_TOTALS - 1, "New.txt", DIR3, &p), BB_ERR_NOT_FOUND);
    CHECK_INT(p.page, 0);

    /* page and total change together, the bookmark stays */
    char *out = NULL;
    size_t n = 0;
    CHECK_INT(bb_dsl_xml_set_pos(XML_TOTALS, sizeof XML_TOTALS - 1, "Read.mobi", DIR3, 101, 201, &out, &n), BB_OK);
    CHECK(strstr(out, "page=\"101\" pages=\"201\">") != NULL);
    CHECK(strstr(out, "<bookmark page=\"150\"") != NULL);
    free(out);
    CHECK_INT(bb_dsl_xml_set_pos(XML_TOTALS, sizeof XML_TOTALS - 1, "Read.mobi", DIR3, 9, 0, &out, &n), BB_OK);
    CHECK(strstr(out, "page=\"9\" pages=\"0\">") != NULL); /* unknown total: the old one must not be trusted */
    free(out);
    CHECK_INT(bb_dsl_xml_set_pos(XML_TOTALS, sizeof XML_TOTALS - 1, "Comic.cbz", DIR3, 30, 0, &out, &n), BB_OK);
    CHECK(strstr(out, "page=\"30\"/>") != NULL);
    free(out);
}

static void test_place(void)
{
    uint32_t page = 0, pages = 0;
    bb_dsl_pos fresh = {0, 0, 0}, read = {51, 201, 150}, marked = {51, 0, 60};

    CHECK_INT(bb_dsl_place(&fresh, 0.5, 40, 80, &page, &pages), BB_OK);
    CHECK_INT(page, 40);
    CHECK_INT(pages, 80);
    CHECK_INT(bb_dsl_place(&read, 0.5, 0, 0, &page, &pages), BB_OK);
    CHECK_INT(pages, 201);
    CHECK(page >= 100 && page <= 102);
    CHECK_INT(bb_dsl_place(&marked, 0.5, 0, 0, &page, &pages), BB_ERR_CONFLICT); /* a total would move the bookmarks */
    CHECK_INT(bb_dsl_place(&marked, 0.5, 40, 80, &page, &pages), BB_OK);
    CHECK_INT(page, 40);
    CHECK_INT(pages, 0);

    /* wherever we put it, 3DSlibris opens the right place with any layout */
    static const uint32_t layouts[] = {1, 2, 37, 735, 5000};
    for (int i = 0; i <= 100; i++) {
        for (size_t k = 0; k < sizeof layouts / sizeof *layouts; k++) {
            const bb_dsl_pos *cur[2] = {&fresh, &read};
            for (int c = 0; c < 2; c++) {
                bb_dsl_pos w = *cur[c];
                CHECK_INT(bb_dsl_place(cur[c], i / 100.0, 0, 0, &w.page, &w.pages), BB_OK);
                double got = dsl_reopen(&w, layouts[k]), want = 1 + i / 100.0 * (layouts[k] - 1);
                double slack = 1.6 + (c ? layouts[k] / 200.0 : 0);
                CHECK(got >= 1 && got <= layouts[k] && got - want < slack && want - got < slack);
            }
        }
    }
}

static const char KR_PDF[] =
    "return {\n"
    "    [\"doc_pages\"] = 200,\n"
    "    [\"highlight\"] = {},\n"
    "    [\"last_page\"] = 50,\n"
    "    [\"percent_finished\"] = 0.25,\n"
    "}\n";

static void test_kr_pages(void)
{
    bb_kr_meta m;
    char *out = NULL, buf[512];
    size_t n = 0;
    CHECK_INT(bb_kr_parse(KR_PDF, sizeof KR_PDF - 1, &m), BB_OK);
    CHECK_INT(m.page, 50);
    CHECK_INT(m.pages, 200);
    CHECK_INT(bb_kr_total(&m), 200);
    CHECK_INT(bb_kr_patch(KR_PDF, sizeof KR_PDF - 1, (bb_kr_pos){-1, 120}, &out, &n), BB_OK);
    CHECK(strstr(out, "[\"last_page\"] = 120,") != NULL);
    CHECK(strstr(out, "[\"highlight\"]") != NULL);
    CHECK(strstr(out, "last_percent") == NULL);
    CHECK_INT(bb_kr_parse(out, n, &m), BB_OK);
    CHECK_INT(m.page, 120);
    CHECK(m.percent > 0.58 && m.percent < 0.61);
    free(out);

    const char *no_total = "return {\n    [\"last_page\"] = 50,\n    [\"percent_finished\"] = 0.25,\n}\n";
    CHECK_INT(bb_kr_parse(no_total, strlen(no_total), &m), BB_OK);
    CHECK_INT(bb_kr_total(&m), 200);
    const char *unknown = "return {\n    [\"last_page\"] = 50,\n}\n";
    CHECK_INT(bb_kr_parse(unknown, strlen(unknown), &m), BB_OK);
    CHECK(m.percent < 0);
    CHECK_INT(bb_kr_total(&m), 0);
    CHECK_INT(bb_kr_patch(unknown, strlen(unknown), (bb_kr_pos){-1, 7}, &out, &n), BB_OK);
    CHECK(strstr(out, "= 7,") != NULL && strstr(out, "percent_finished") == NULL);
    free(out);

    n = bb_kr_build(buf, sizeof buf, (bb_kr_pos){-1, 33});
    CHECK_INT(bb_kr_parse(buf, n, &m), BB_OK);
    CHECK_INT(m.page, 33);
    CHECK(strstr(buf, "percent") == NULL);
}

/* Each format, KOReader -> 3DSlibris -> KOReader, for a book new to both sides. */
static void test_every_format(void)
{
    static const struct { const char *name, *meta; bool pages; } f[] = {
        {"B.epub", "/b/B.sdr/metadata.epub.lua", false},   {"B.fb2", "/b/B.sdr/metadata.fb2.lua", false},
        {"B.fb2.zip", "/b/B.fb2.sdr/metadata.zip.lua", false}, {"B.mobi", "/b/B.sdr/metadata.mobi.lua", false},
        {"B.prc", "/b/B.sdr/metadata.prc.lua", false},     {"B.azw", "/b/B.sdr/metadata.azw.lua", false},
        {"B.docx", "/b/B.sdr/metadata.docx.lua", false},   {"B.docm", "/b/B.sdr/metadata.docm.lua", false},
        {"B.odt", "/b/B.sdr/metadata.odt.lua", false},     {"B.rtf", "/b/B.sdr/metadata.rtf.lua", false},
        {"B.txt", "/b/B.sdr/metadata.txt.lua", false},     {"B.md", "/b/B.sdr/metadata.md.lua", false},
        {"B.PDF", "/b/B.sdr/metadata.PDF.lua", true},      {"B.xps", "/b/B.sdr/metadata.xps.lua", true},
        {"B.cbz", "/b/B.sdr/metadata.cbz.lua", true},      {"B.djvu", "/b/B.sdr/metadata.djvu.lua", true},
        {"B.djv", "/b/B.sdr/metadata.djv.lua", true},
    };
    for (size_t i = 0; i < sizeof f / sizeof *f; i++) {
        char path[64], meta[128], lua[512], *xml = NULL;
        size_t n, xn = 0;
        bb_kr_meta m;
        bb_dsl_pos p;
        CHECK_INT(bb_book_kind_of(f[i].name), f[i].pages ? BB_BOOK_PAGES : BB_BOOK_TEXT);
        snprintf(path, sizeof path, "/b/%s", f[i].name);
        CHECK_INT(bb_kr_meta_path(path, meta, sizeof meta), BB_OK);
        CHECK_STR(meta, f[i].meta);

        bb_kr_pos start = {f[i].pages ? -1 : 0.42, f[i].pages ? 42 : 0}, back = {-1, 0};
        n = bb_kr_build(lua, sizeof lua, start);
        CHECK_INT(bb_kr_parse(lua, n, &m), BB_OK);
        uint32_t page = m.page, pages = 0;
        CHECK_INT(bb_dsl_xml_get_pos(XML_TOTALS, sizeof XML_TOTALS - 1, f[i].name, DIR3, &p), BB_ERR_NOT_FOUND);
        if (!f[i].pages) CHECK_INT(bb_dsl_place(&p, m.percent, 0, 0, &page, &pages), BB_OK);
        CHECK_INT(bb_dsl_xml_set_pos(XML_TOTALS, sizeof XML_TOTALS - 1, f[i].name, DIR3, page, pages, &xml, &xn), BB_OK);
        CHECK_INT(bb_dsl_xml_get_pos(xml, xn, f[i].name, DIR3, &p), BB_OK);
        if (f[i].pages) {
            CHECK_INT(p.page, 42);
            CHECK_INT(p.pages, 0);
            back.page = p.page;
        } else {
            p.page = dsl_reopen(&p, 300); /* 3DSlibris opens the book and saves its own layout */
            p.pages = 300;
            CHECK(p.page >= 125 && p.page <= 127);
            CHECK(bb_dsl_pos_percent(&p, &back.percent));
        }
        free(xml);
        n = bb_kr_build(lua, sizeof lua, back);
        CHECK_INT(bb_kr_parse(lua, n, &m), BB_OK);
        if (f[i].pages) CHECK_INT(m.page, 42);
        else CHECK(m.percent > 0.41 && m.percent < 0.43);
    }
}

static void test_patch(void)
{
    char *out = NULL;
    size_t n = 0;
    CHECK_INT(bb_kr_patch(KR_LUA, sizeof KR_LUA - 1, ((bb_kr_pos){0.5, 0}), &out, &n), BB_OK);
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
    CHECK_INT(bb_kr_patch(out, n, ((bb_kr_pos){0.75, 0}), &again, &n2), BB_OK); /* patching twice replaces, not duplicates */
    CHECK(strstr(again, "0.750000") != NULL && strstr(again, "0.500000") == NULL);
    free(again);
    free(out);

    /* no percent_finished yet: added after the opening brace */
    const char *bare = "return {\n    [\"summary\"] = {},\n}\n";
    CHECK_INT(bb_kr_patch(bare, strlen(bare), ((bb_kr_pos){0.25, 0}), &out, &n), BB_OK);
    CHECK_INT(bb_kr_parse(out, n, &m), BB_OK);
    free(out);
    CHECK_INT(bb_kr_patch("nothing here", 12, ((bb_kr_pos){0.25, 0}), &out, &n), BB_ERR_PARSE);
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
    CHECK_INT(bb_kr_write(&api, mp, ((bb_kr_pos){0.4, 0})), BB_OK);
    CHECK(strstr(g_put, "percent_finished") != NULL);
    CHECK_STR(g_put_hdr, "If-None-Match: *");

    g_have_file = true; /* existing metadata: patched and replaced, highlights kept */
    g_file = KR_LUA;
    CHECK_INT(bb_kr_write(&api, mp, ((bb_kr_pos){0.9, 0})), BB_OK);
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
    RUN(test_xml_totals);
    RUN(test_place);
    RUN(test_kr_pages);
    RUN(test_every_format);
    RUN(test_files);
    RUN(test_patch);
    RUN(test_kr_write);
    return TEST_RESULT();
}
