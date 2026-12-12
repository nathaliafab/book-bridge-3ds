/* Tests: EPUB title/author/cover extraction (epub_meta.c) and cover decoding (cover.c). */
#include "minitest.h"

#include "cover.h"
#include "epub_meta.h"

typedef struct mem {
    const uint8_t *data;
    size_t len;
    int reads;
    int fail_after; /* -1: never */
    volatile bool cancel;
} mem;

static bb_status mem_read(void *ctx, int64_t off, void *dst, size_t len)
{
    mem *m = ctx;
    m->reads++;
    if (m->fail_after >= 0 && m->reads > m->fail_after) return BB_ERR_NETWORK;
    if (off < 0 || (uint64_t)off + len > m->len) return BB_ERR_IO;
    memcpy(dst, m->data + off, len);
    return BB_OK;
}

static void mem_init(mem *m, bb_epub_src *s, const void *data, size_t len)
{
    m->data = data;
    m->len = len;
    m->reads = 0;
    m->fail_after = -1;
    m->cancel = false;
    s->read = mem_read;
    s->size = (int64_t)len;
    s->ctx = m;
    s->cancel = &m->cancel;
}

static bb_status read_fx(const char *name, bool cover, bb_epub_meta *meta, int *reads)
{
    size_t len;
    char *buf = read_fixture(name, &len);
    mem m;
    bb_epub_src s;
    mem_init(&m, &s, buf, len);
    bb_status st = bb_epub_read_meta(&s, cover, meta);
    if (reads) *reads = m.reads;
    free(buf);
    return st;
}

static void test_book(void)
{
    bb_epub_meta m;
    int reads = 0;
    CHECK_INT(read_fx("book.epub", true, &m, &reads), BB_OK);
    CHECK_STR(m.title, "Dom Casmurro");
    CHECK_STR(m.author, "Machado de Assis");
    CHECK(m.cover != NULL && m.cover_len > 8);
    CHECK(reads <= 8);

    uint8_t *px = NULL;
    int w = 0, h = 0;
    CHECK_INT(bb_cover_decode(m.cover, m.cover_len, 400, 400, &px, &w, &h), BB_OK);
    CHECK_INT(w, 40);
    CHECK_INT(h, 60);
    if (px) {
        CHECK_INT(px[3], 255);
        CHECK(px[0] != px[1] || px[1] != px[2] || px[0] != 0); /* not blank */
    }
    free(px);

    CHECK_INT(bb_cover_decode(m.cover, m.cover_len, 20, 20, &px, &w, &h), BB_OK);
    CHECK_INT(w, 13);
    CHECK_INT(h, 20);
    free(px);
    CHECK_INT(bb_cover_decode(m.cover, m.cover_len, 10, 100, &px, &w, &h), BB_OK);
    CHECK_INT(w, 10);
    CHECK_INT(h, 15);
    free(px);
    CHECK_INT(bb_cover_decode(m.cover, m.cover_len, 0, 5, &px, &w, &h), BB_ERR_INVALID_ARG);
    bb_epub_meta_free(&m);
    CHECK(m.cover == NULL);

    CHECK_INT(read_fx("book.epub", false, &m, &reads), BB_OK);
    CHECK_STR(m.title, "Dom Casmurro");
    CHECK(m.cover == NULL);
    CHECK(reads <= 4);
    bb_epub_meta_free(&m);
}

static void test_variants(void)
{
    bb_epub_meta m;
    CHECK_INT(read_fx("nocover.epub", true, &m, NULL), BB_OK);
    CHECK_STR(m.title, "Pride & Prejudice <1813>");
    CHECK_STR(m.author, "Jane Austen");
    CHECK(m.cover == NULL);
    bb_epub_meta_free(&m);

    /* EPUB3 properties="cover-image", single quotes, attributes reversed, ../ and %20 in the href, JPEG */
    CHECK_INT(read_fx("epub3.epub", true, &m, NULL), BB_OK);
    CHECK_STR(m.title, "Caf\xC3\xA9 \xE2\x82\xAC");
    CHECK_STR(m.author, "Ana Maria");
    CHECK(m.cover != NULL);
    if (m.cover) {
        uint8_t *px = NULL;
        int w = 0, h = 0;
        CHECK_INT(bb_cover_decode(m.cover, m.cover_len, 400, 400, &px, &w, &h), BB_OK);
        CHECK_INT(w, 96);
        CHECK_INT(h, 144);
        free(px);
        CHECK_INT(bb_cover_decode(m.cover, m.cover_len, 50, 50, &px, &w, &h), BB_OK);
        CHECK_INT(w, 33);
        CHECK_INT(h, 50);
        if (px) CHECK(px[0] > 150 && px[2] < 100); /* the JPEG is reddish */
        free(px);
    }
    bb_epub_meta_free(&m);

    CHECK_INT(read_fx("longtitle.epub", false, &m, NULL), BB_OK);
    size_t n = strlen(m.title);
    CHECK(n > 100 && n < sizeof m.title && n % 2 == 0); /* cut between two-byte characters */
    for (size_t i = 0; i + 1 < n; i += 2) {
        CHECK((unsigned char)m.title[i] == 0xC3 && (unsigned char)m.title[i + 1] == 0xA9);
        if (bb_t_fail) break;
    }
    bb_epub_meta_free(&m);
}

static void test_bad_input(void)
{
    bb_epub_meta m;
    uint8_t junk[300];
    for (size_t i = 0; i < sizeof junk; i++) junk[i] = (uint8_t)(i * 31 + 7);
    mem mm;
    bb_epub_src s;
    mem_init(&mm, &s, junk, sizeof junk);
    CHECK_INT(bb_epub_read_meta(&s, true, &m), BB_ERR_PARSE);
    CHECK(m.cover == NULL);
    mem_init(&mm, &s, junk, 10);
    CHECK_INT(bb_epub_read_meta(&s, true, &m), BB_ERR_PARSE);
    mem_init(&mm, &s, junk, 0);
    CHECK_INT(bb_epub_read_meta(&s, true, &m), BB_ERR_PARSE);
    CHECK_INT(bb_epub_read_meta(NULL, true, &m), BB_ERR_INVALID_ARG);

    size_t len;
    char *buf = read_fixture("book.epub", &len);
    /* truncations never crash; without the end record they are not a zip */
    for (size_t cut = 0; cut < len; cut += 7) {
        mem_init(&mm, &s, buf, cut);
        bb_status st = bb_epub_read_meta(&s, true, &m);
        CHECK(st == BB_ERR_PARSE || st == BB_OK);
        bb_epub_meta_free(&m);
    }
    mem_init(&mm, &s, buf, len - 1);
    CHECK_INT(bb_epub_read_meta(&s, true, &m), BB_ERR_PARSE);

    /* a flipped byte anywhere never crashes */
    uint8_t *copy = malloc(len);
    for (size_t i = 0; i < len; i++) {
        memcpy(copy, buf, len);
        copy[i] ^= 0xFF;
        mem_init(&mm, &s, copy, len);
        bb_status st = bb_epub_read_meta(&s, true, &m);
        CHECK(st == BB_OK || st == BB_ERR_PARSE || st == BB_ERR_TOO_BIG);
        bb_epub_meta_free(&m);
    }

    /* a read error from the source is passed on */
    mem_init(&mm, &s, buf, len);
    mm.fail_after = 0;
    CHECK_INT(bb_epub_read_meta(&s, true, &m), BB_ERR_NETWORK);
    mm.fail_after = 2;
    mm.reads = 0;
    CHECK_INT(bb_epub_read_meta(&s, true, &m), BB_ERR_NETWORK);
    CHECK(m.cover == NULL);

    /* a zip comment after the end record is skipped */
    const char *comment = "hello comment";
    size_t clen = strlen(comment);
    uint8_t *cm = malloc(len + clen);
    memcpy(cm, buf, len);
    cm[len - 2] = (uint8_t)clen;
    cm[len - 1] = 0;
    memcpy(cm + len, comment, clen);
    mem_init(&mm, &s, cm, len + clen);
    CHECK_INT(bb_epub_read_meta(&s, true, &m), BB_OK);
    CHECK_STR(m.title, "Dom Casmurro");
    bb_epub_meta_free(&m);
    free(cm);
    free(copy);
    free(buf);
}

static void test_cancel(void)
{
    size_t len;
    char *buf = read_fixture("book.epub", &len);
    mem mm;
    bb_epub_src s;
    bb_epub_meta m;
    mem_init(&mm, &s, buf, len);
    mm.cancel = true;
    CHECK_INT(bb_epub_read_meta(&s, true, &m), BB_ERR_CANCELLED);
    CHECK_INT(mm.reads, 0);
    CHECK(m.cover == NULL);
    s.cancel = NULL;
    CHECK_INT(bb_epub_read_meta(&s, true, &m), BB_OK);
    bb_epub_meta_free(&m);
    free(buf);
}

/* PNG signature + IHDR + an IDAT header: enough for the size checks, which run before decoding */
static size_t png_header(uint8_t *p, uint32_t w, uint32_t h)
{
    static const uint8_t head[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    memcpy(p, head, sizeof head);
    uint8_t *q = p + sizeof head;
    for (int i = 0; i < 4; i++) q[i] = (uint8_t)(w >> (24 - 8 * i));
    for (int i = 0; i < 4; i++) q[4 + i] = (uint8_t)(h >> (24 - 8 * i));
    q[8] = 8;
    q[9] = 2;
    q[10] = q[11] = q[12] = 0;
    memset(q + 13, 0, 4); /* bogus CRC */
    static const uint8_t idat[] = {0, 0, 0, 0, 'I', 'D', 'A', 'T'};
    memcpy(q + 17, idat, sizeof idat);
    return sizeof head + 25;
}

static void test_cover_limits(void)
{
    uint8_t png[64];
    uint8_t *px = NULL;
    int w, h;
    size_t n = png_header(png, 9000, 10);
    CHECK_INT(bb_cover_decode(png, n, 100, 100, &px, &w, &h), BB_ERR_TOO_BIG);
    n = png_header(png, 2000, 2000); /* 4,000,000 pixels */
    CHECK_INT(bb_cover_decode(png, n, 100, 100, &px, &w, &h), BB_ERR_TOO_BIG);
    CHECK(px == NULL);
    const uint8_t garbage[] = "definitely not an image";
    CHECK_INT(bb_cover_decode(garbage, sizeof garbage, 100, 100, &px, &w, &h), BB_ERR_PARSE);
    CHECK_INT(bb_cover_decode(garbage, 0, 100, 100, &px, &w, &h), BB_ERR_PARSE);
    CHECK_INT(bb_cover_decode(NULL, 5, 100, 100, &px, &w, &h), BB_ERR_INVALID_ARG);
}

int main(void)
{
    RUN(test_book);
    RUN(test_variants);
    RUN(test_bad_input);
    RUN(test_cancel);
    RUN(test_cover_limits);
    return TEST_RESULT();
}
