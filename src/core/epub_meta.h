/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_EPUB_META_H
#define BB_EPUB_META_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bb_status.h"

/* Random-access view of an EPUB (a file, or ranged HTTP reads). */
typedef struct bb_epub_src {
    /* Reads exactly len bytes at offset off into dst. Returns BB_OK or an error. */
    bb_status (*read)(void *ctx, int64_t off, void *dst, size_t len);
    int64_t size;      /* total file size */
    void *ctx;
    volatile const bool *cancel; /* may be NULL; checked before every read, gives BB_ERR_CANCELLED */
} bb_epub_src;

typedef struct bb_epub_meta {
    char title[160];   /* UTF-8, "" when absent */
    char author[96];   /* first dc:creator, "" when absent */
    uint8_t *cover;    /* raw JPEG/PNG bytes of the cover image, malloc'd, NULL when none/too big */
    size_t cover_len;
} bb_epub_meta;

/*
 * Reads title, author and (optionally) the cover image without fetching the whole file:
 * about 5 reads. BB_ERR_PARSE when src is not a readable ZIP/EPUB; a missing title, author or
 * cover is not an error. Free with bb_epub_meta_free() on BB_OK.
 */
bb_status bb_epub_read_meta(const bb_epub_src *src, bool want_cover, bb_epub_meta *out);
void bb_epub_meta_free(bb_epub_meta *m);

#endif
