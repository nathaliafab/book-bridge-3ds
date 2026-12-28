#include "minitest.h"

#include "entry.h"
#include "filename.h"
#include "library.h"
#include "zenfm_json.h"

static void san(const char *in, const char *expect)
{
    char out[BB_FILENAME_MAX_DEFAULT + 1];
    bb_status r = bb_filename_sanitize(in, BB_FILENAME_MAX_DEFAULT, out, sizeof out);
    if (expect) {
        CHECK_INT(r, BB_OK);
        CHECK_STR(out, expect);
    } else {
        CHECK(r != BB_OK);
    }
}

static void test_sanitize(void)
{
    san("Frankenstein - Mary Shelley.epub", "Frankenstein - Mary Shelley.epub");
    san("a/b\\c.epub", "c.epub");
    san("../../etc/passwd.epub", "passwd.epub");
    san("bad:name?.epub", "bad_name_.epub");
    san("x\ty\x01z.epub", "x_y_z.epub");
    san("  spaced.epub. ", "spaced.epub");
    san("CON.epub", "_CON.epub");
    san("com1.pdf", "_com1.pdf");
    san("Console.epub", "Console.epub");
    san("..", NULL);
    san("...", NULL);
    san("", NULL);
    san("   ", NULL);
    san("caf\xC3.epub", "caf_.epub");
    san("a\xC0\x80.epub", "a__.epub");                 /* overlong */
    san("a\xED\xA0\x80.epub", "a___.epub");            /* surrogate */
    san("M\xC3\xA1 \xE2\x80\x99s.epub", "M\xC3\xA1 \xE2\x80\x99s.epub");
    san("Jos\xC3\xA9 [x] -- 1899.epub", "Jos\xC3\xA9 [x] -- 1899.epub");

    char out[BB_FILENAME_MAX_DEFAULT + 1];
    CHECK_INT(bb_filename_sanitize(NULL, 96, out, sizeof out), BB_ERR_INVALID_ARG);
    CHECK_INT(bb_filename_sanitize("a.epub", 96, out, 50), BB_ERR_INVALID_ARG);
    CHECK_INT(bb_filename_sanitize("a.epub", 4, out, sizeof out), BB_ERR_INVALID_ARG);
}

static void test_truncate(void)
{
    char in[300], out[BB_FILENAME_MAX_DEFAULT + 1];
    memset(in, 'a', 200);
    strcpy(in + 200, ".epub");
    CHECK_INT(bb_filename_sanitize(in, BB_FILENAME_MAX_DEFAULT, out, sizeof out), BB_OK);
    CHECK_INT(strlen(out), BB_FILENAME_MAX_DEFAULT);
    CHECK(strcmp(out + strlen(out) - 5, ".epub") == 0);

    size_t n = 0;
    for (int i = 0; i < 100; i++) { in[n++] = (char)0xC3; in[n++] = (char)0xA1; }
    strcpy(in + n, ".epub");
    for (size_t max = 20; max < 40; max++) {
        char o2[64];
        CHECK_INT(bb_filename_sanitize(in, max, o2, sizeof o2), BB_OK);
        size_t len = strlen(o2);
        CHECK(len <= max);
        CHECK(strcmp(o2 + len - 5, ".epub") == 0);
        size_t stem = len - 5;
        CHECK_INT(stem % 2, 0);
        for (size_t i = 0; i < stem; i += 2)
            CHECK((unsigned char)o2[i] == 0xC3 && (unsigned char)o2[i + 1] == 0xA1);
    }

    const char *real = "Pride and Prejudice (Annotated Edition) -- [author not identified], "
                       "Jane Austen -- 1813 -- Example Publisher -- 9780000000000 -- "
                       "c34333e224a897860ccbc6f1e1dd81f4 -- Example Library\xE2\x80\x99s Archive.epub";
    CHECK_INT(bb_filename_sanitize(real, BB_FILENAME_MAX_DEFAULT, out, sizeof out), BB_OK);
    CHECK(strlen(out) <= BB_FILENAME_MAX_DEFAULT);
    CHECK(bb_filename_ext_allowed(out));
    CHECK(strncmp(out, "Pride an", 8) == 0);

    memset(in, 'b', 200);
    in[200] = '\0';
    CHECK_INT(bb_filename_sanitize(in, 32, out, sizeof out), BB_OK);
    CHECK_INT(strlen(out), 32);
}

static void test_formats(void)
{
    static const char *const text[] = {"epub", "fb2", "fb2.zip", "mobi", "prc", "azw", "docx", "docm", "odt", "rtf", "txt", "md"};
    static const char *const pages[] = {"pdf", "xps", "cbz", "djvu", "djv"};
    static const char *const no[] = {"fbz", "markdown", "azw3", "kfx", "cbr", "cb7", "zip", "epub.zip", "html", "lua", "jpg", "epub2", "xpdf"};
    char name[40], out[BB_FILENAME_MAX_DEFAULT + 1];
    for (size_t i = 0; i < sizeof text / sizeof *text + sizeof pages / sizeof *pages; i++) {
        bool t = i < sizeof text / sizeof *text;
        const char *ext = t ? text[i] : pages[i - sizeof text / sizeof *text];
        bb_book_kind kind = t ? BB_BOOK_TEXT : BB_BOOK_PAGES;
        snprintf(name, sizeof name, "My.Book v2.%s", ext);
        CHECK_INT(bb_book_kind_of(name), kind);
        CHECK(bb_filename_ext_allowed(name));
        CHECK_INT(bb_filename_stem_len(name), 10);
        CHECK_INT(bb_filename_sanitize(name, 96, out, sizeof out), BB_OK);
        CHECK_STR(out, name);
        for (char *p = name; *p; p++)
            if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
        CHECK_INT(bb_book_kind_of(name), kind);
        CHECK_INT(bb_filename_stem_len(name), 10);
        snprintf(name, sizeof name, ".%s", ext); /* only an extension */
        CHECK_INT(bb_book_kind_of(name), BB_BOOK_NONE);
        CHECK(!bb_filename_ext_allowed(ext));
    }
    for (size_t i = 0; i < sizeof no / sizeof *no; i++) {
        snprintf(name, sizeof name, "Book.%s", no[i]);
        CHECK(!bb_filename_ext_allowed(name));
    }
    CHECK(!bb_filename_ext_allowed("Book"));
    CHECK(!bb_filename_ext_allowed(""));
    CHECK(!bb_filename_ext_allowed(NULL));
}

static void test_fb2_zip(void)
{
    char in[200], out[BB_FILENAME_MAX_DEFAULT + 1];
    memset(in, 'a', 150);
    strcpy(in + 150, ".fb2.zip");
    CHECK_INT(bb_filename_sanitize(in, 96, out, sizeof out), BB_OK);
    CHECK_INT(strlen(out), 96);
    CHECK_STR(out + 96 - 8, ".fb2.zip");
    CHECK(bb_filename_ext_allowed(out));
}

typedef struct taken { const char *names[4]; size_t n; bool all; } taken;

static bool is_taken(const char *name, void *ctx)
{
    taken *t = ctx;
    if (t->all) return true;
    for (size_t i = 0; i < t->n; i++)
        if (strcmp(t->names[i], name) == 0) return true;
    return false;
}

static void test_unique(void)
{
    char name[200];
    taken t = {{"a.epub", "a (1).epub"}, 2, false};
    strcpy(name, "a.epub");
    CHECK_INT(bb_filename_make_unique(name, sizeof name, 96, is_taken, &t), BB_OK);
    CHECK_STR(name, "a (2).epub");

    taken z = {{"a.fb2.zip"}, 1, false};
    strcpy(name, "a.fb2.zip");
    CHECK_INT(bb_filename_make_unique(name, sizeof name, 96, is_taken, &z), BB_OK);
    CHECK_STR(name, "a (1).fb2.zip");

    taken none = {{0}, 0, false};
    strcpy(name, "b.epub");
    CHECK_INT(bb_filename_make_unique(name, sizeof name, 96, is_taken, &none), BB_OK);
    CHECK_STR(name, "b.epub");

    taken all = {{0}, 0, true};
    strcpy(name, "c.epub");
    CHECK_INT(bb_filename_make_unique(name, sizeof name, 96, is_taken, &all), BB_ERR_CONFLICT);

    char longn[97];
    memset(longn, 'x', 91);
    strcpy(longn + 91, ".epub");
    taken one = {{0}, 1, false};
    one.names[0] = longn;
    char copy[200];
    strcpy(copy, longn);
    CHECK_INT(bb_filename_make_unique(copy, sizeof copy, 96, is_taken, &one), BB_OK);
    CHECK(strlen(copy) <= 96);
    CHECK(strstr(copy, " (1).epub") != NULL);
}

static bb_entry_list load(const char *fixture)
{
    size_t len;
    char *json = read_fixture(fixture, &len);
    bb_entry_list l;
    bb_entry_list_init(&l);
    CHECK_INT(bb_json_parse_listing(json, len, &l), BB_OK);
    free(json);
    return l;
}

static void test_listing_and_library(void)
{
    bb_entry_list l = load("files_listing.json");
    CHECK_INT(l.count, 6);
    CHECK_INT(l.skipped, 0);
    CHECK(!l.truncated);
    CHECK_INT(l.items[2].size, 355290);
    CHECK_STR(l.items[2].name, "Frankenstein - Mary Shelley.epub");
    CHECK_STR(l.items[2].path, "/documents/Downloads/books/Frankenstein - Mary Shelley.epub");
    CHECK_INT(l.items[0].type, BB_ENTRY_DIR);
    CHECK(bb_name_is_sdr(l.items[0].name));
    CHECK(strstr(l.items[3].name, "\xE2\x80\x99") != NULL);

    bb_library_filter_browse(&l);
    CHECK_INT(l.count, 4);
    for (size_t i = 0; i < l.count; i++) CHECK(!bb_name_is_sdr(l.items[i].name));
    bb_library_sort(&l);
    CHECK_STR(l.items[0].name, "Alice\xE2\x80\x99s Adventures in Wonderland -- Lewis Carroll [Illustrated].epub");
    CHECK_STR(l.items[1].name, "Dom Casmurro -- Machado de Assis -- 1899.epub");
    bb_entry_list_free(&l);

    bb_entry_list s = load("search_result.json");
    CHECK_INT(s.count, 6);
    bb_library_filter_books(&s);
    CHECK_INT(s.count, 3);
    for (size_t i = 0; i < s.count; i++) {
        CHECK(bb_entry_is_book(&s.items[i]));
        CHECK(strstr(s.items[i].path, ".sdr/") == NULL);
        CHECK(strncmp(s.items[i].path, "/koreader/", 10) != 0);
    }
    bb_entry_list_free(&s);
}

static void test_merge(void)
{
    bb_entry_list k, l;
    bb_entry_list_init(&k);
    bb_entry_list_init(&l);
    bb_entry_list_push(&k, "Series", "/documents/Series", BB_ENTRY_DIR, 0);
    bb_entry_list_push(&k, "Book A.epub", "/documents/Book A.epub", BB_ENTRY_FILE, 10);
    bb_entry_list_push(&k, "Odd:Name.epub", "/documents/Odd:Name.epub", BB_ENTRY_FILE, 20);
    bb_entry_list_push(&k, "Only Reader.epub", "/documents/Only Reader.epub", BB_ENTRY_FILE, 30);
    bb_entry_list_push(&l, "book a.EPUB", "sdmc:/b/book a.EPUB", BB_ENTRY_FILE, 10);   /* case differs */
    bb_entry_list_push(&l, "Odd_Name.epub", "sdmc:/b/Odd_Name.epub", BB_ENTRY_FILE, 20); /* sanitised ':' */
    bb_entry_list_push(&l, "Only 3DS.epub", "sdmc:/b/Only 3DS.epub", BB_ENTRY_FILE, 40);

    /* a 3DS name over 96 bytes is stored on the device cut to 96 bytes: still the same book */
    char longname[160], cut[128];
    memset(longname, 'x', 120);
    strcpy(longname + 120, ".epub");
    CHECK_INT(bb_filename_sanitize(longname, BB_FILENAME_MAX_DEFAULT, cut, sizeof cut), BB_OK);
    CHECK(strlen(cut) < strlen(longname));
    bb_entry_list_push(&k, cut, "/documents/cut.epub", BB_ENTRY_FILE, 5);
    bb_entry_list_push(&l, longname, "sdmc:/b/long.epub", BB_ENTRY_FILE, 5);

    bb_row rows[9];
    size_t n = bb_library_merge(&k, &l, rows);
    CHECK_INT(n, 6); /* the long book is one row, on both devices */
    bb_library_sort_rows(rows, n);
    CHECK(rows[0].dir && rows[0].remote && !rows[0].local);
    CHECK_STR(rows[1].remote->name, "Book A.epub");
    CHECK(rows[1].local != NULL);
    CHECK_STR(rows[2].remote->name, "Odd:Name.epub");
    CHECK(rows[2].local != NULL);
    CHECK(!rows[3].remote && rows[3].local);
    CHECK(rows[4].remote && !rows[4].local);
    CHECK(rows[5].remote && rows[5].local);                             /* the long name matched its cut copy */
    bb_entry_list_free(&k);
    bb_entry_list_free(&l);
}

static void test_noise_and_sdr(void)
{
    CHECK(bb_path_is_noise("/documents/x/Title.sdr/metadata.epub.lua"));
    CHECK(bb_path_is_noise("/documents/Title.sdr/sub/x"));
    CHECK(bb_path_is_noise("/koreader/cache/a.cr3"));
    CHECK(!bb_path_is_noise("/documents/Title.epub"));
    CHECK(!bb_path_is_noise("/documents/my.sdr-notes/Title.epub")); /* ".sdr" must end the folder name */
    CHECK(bb_path_is_noise(NULL));

    char out[128];
    CHECK_INT(bb_library_sdr_path("/a/Title.epub", out, sizeof out), BB_OK);
    CHECK_STR(out, "/a/Title.sdr");
    CHECK_INT(bb_library_sdr_path("/a/My.Book.v2.epub", out, sizeof out), BB_OK);
    CHECK_STR(out, "/a/My.Book.v2.sdr");
    CHECK_INT(bb_library_sdr_path("/a/Title.fb2.zip", out, sizeof out), BB_OK);
    CHECK_STR(out, "/a/Title.fb2.sdr"); /* KOReader only drops the last extension */
    CHECK_INT(bb_library_sdr_path("/a.b/NoExt", out, sizeof out), BB_ERR_INVALID_ARG);
    CHECK_INT(bb_library_sdr_path("/a/Title.epub", out, 6), BB_ERR_TOO_BIG);
}

static void test_entry_list(void)
{
    bb_entry_list l;
    bb_entry_list_init(&l);
    for (int i = 0; i < 100; i++) {
        char n[32];
        snprintf(n, sizeof n, "f%03d.epub", i);
        CHECK_INT(bb_entry_list_push(&l, n, "/x", BB_ENTRY_FILE, i), BB_OK);
    }
    CHECK_INT(l.count, 100);
    bb_entry_list_remove(&l, 0);
    CHECK_INT(l.count, 99);
    CHECK_STR(l.items[0].name, "f001.epub");
    bb_entry_list_remove(&l, 500);
    CHECK_INT(l.count, 99);
    bb_entry_list_free(&l);
    CHECK_INT(l.count, 0);
    CHECK_INT(bb_entry_list_push(&l, NULL, "/x", BB_ENTRY_FILE, 0), BB_ERR_INVALID_ARG);
    bb_entry_list_free(&l);
}

int main(void)
{
    RUN(test_sanitize);
    RUN(test_truncate);
    RUN(test_formats);
    RUN(test_fb2_zip);
    RUN(test_unique);
    RUN(test_listing_and_library);
    RUN(test_merge);
    RUN(test_noise_and_sdr);
    RUN(test_entry_list);
    return TEST_RESULT();
}
