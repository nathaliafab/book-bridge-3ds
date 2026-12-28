/* SPDX-License-Identifier: LicenseRef-TBD
 *
 * Reading progress between KOReader and the 3DS (3DSlibris).
 *
 *  - KOReader keeps "<Title>.sdr/metadata.<ext>.lua" next to each book: percent_finished (0..1), and
 *    last_page (1-based) for books with fixed pages.
 *  - 3DSlibris keeps a 1-based page per book in <base>/3dslibris.xml. For text books it also saves the
 *    total it refers to (pages=".."), and moves the page by itself when the layout has another total.
 *    The page cache of an EPUB, <base>/cache/epub/<hash>.epc, has the words per page: more precise.
 * Books with fixed pages (PDF, CBZ...) carry the page number; text books carry a fraction of the book.
 *
 * Everything here is portable (no 3DS headers). See tests/unit/test_progress.c.
 */
#ifndef BB_PROGRESS_H
#define BB_PROGRESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bb_status.h"
#include "fs.h"
#include "zenfm_api.h"

/* ---- KOReader ---- */

typedef struct bb_kr_meta {
    double percent;     /* percent_finished, 0..1; < 0 when absent */
    uint32_t page;      /* last_page, 0 when absent (text books) */
    uint32_t pages;     /* doc_pages, 0 when absent */
    char title[256];    /* doc_props.title, "" when absent */
} bb_kr_meta;

/* BB_ERR_PARSE when there is no usable position. */
bb_status bb_kr_parse(const char *lua, size_t len, bb_kr_meta *out);

/* A position to write: page for books with fixed pages, or page = 0 and a percent for text books. */
typedef struct bb_kr_pos {
    double percent;
    uint32_t page;
} bb_kr_pos;

/* A minimal metadata file for a book that has none yet. Returns its length, 0 if it does not fit. */
size_t bb_kr_build(char *out, size_t cap, bb_kr_pos pos);

/* "/a/Title.epub" -> "/a/Title.sdr/metadata.epub.lua". Like KOReader, only the last extension counts. */
bb_status bb_kr_meta_path(const char *book_path, char *out, size_t out_size);

/* Downloads and parses the metadata file. BB_ERR_NOT_FOUND when there is none. */
bb_status bb_kr_fetch(bb_api *api, const char *meta_path, bb_kr_meta *out);

/*
 * Changes the reading position inside existing KOReader metadata. Text: sets percent_finished and last_percent
 * and drops last_xpointer (KOReader would prefer it over the percentage). Fixed pages: sets last_page, and
 * percent_finished when the total is known. Highlights, notes and every other setting stay. *out is malloc'd.
 */
bb_status bb_kr_patch(const char *lua, size_t len, bb_kr_pos pos, char **out, size_t *out_len);

/* Patches the book's metadata file, or creates one when it has none. */
bb_status bb_kr_write(bb_api *api, const char *meta_path, bb_kr_pos pos);

/* ---- 3DSlibris ---- */

/* page (1-based) for a fraction, and back. pages == 0 gives 1 / 0.0. */
uint32_t bb_progress_to_page(double percent, uint32_t pages);
double bb_progress_from_page(uint32_t page, uint32_t pages);

/*
 * Is this .epc the page cache of the book called title? BB_OK and *pages when it is,
 * BB_ERR_NOT_FOUND when it belongs to another book or has a layout we do not know.
 * Understands the v25 block cache (title in the index at the end) and the older formats
 * (title right after a 32-byte header).
 */

/*
 * Same, and also the cache format version (25 = current block cache; older numbers are caches left by
 * old 3DSlibris releases, with other page counts). When a book has several caches, prefer the highest
 * version, then the newest file: an old cache from another layout gives the wrong total.
 */
bb_status bb_dsl_epc_probe(bb_fs *fs, const char *epc_path, const char *title, uint32_t *pages,
                              uint32_t *version);

/*
 * Where each page starts, in words of text (v25 caches only): starts[p] = words before page p+1, and
 * starts[pages] = the book's total. Pages are not equally long (chapter breaks, short pages), so converting
 * a reading position through this follows the amount of text, which is what KOReader's percentage tracks.
 * *starts is malloc'd (pages + 1 entries); BB_ERR_NOT_FOUND for older formats.
 */
bb_status bb_dsl_epc_starts(bb_fs *fs, const char *epc_path, uint32_t **starts, uint32_t *pages);
uint32_t bb_progress_to_page_w(double percent, const uint32_t *starts, uint32_t pages);
double bb_progress_from_page_w(uint32_t page, const uint32_t *starts, uint32_t pages);

/* cache/covers/manifest.txt: lines "cover<TAB>title<TAB>book path". BB_ERR_NOT_FOUND if absent. */
bb_status bb_dsl_manifest_title(const char *manifest, size_t len, const char *book_path, char *title,
                                size_t title_size);

/* Total pages of a book with fixed pages, 0 when KOReader did not save it. */
uint32_t bb_kr_total(const bb_kr_meta *m);

/* What 3dslibris.xml says about a book. */
typedef struct bb_dsl_pos {
    uint32_t page;         /* 1-based, 0 when it has none */
    uint32_t pages;        /* the total that page and the bookmarks refer to, 0 when absent */
    uint32_t max_bookmark; /* 0 when it has none */
} bb_dsl_pos;

/* BB_ERR_NOT_FOUND if there is no <book file=".." folder="..">. */
bb_status bb_dsl_xml_get_pos(const char *xml, size_t len, const char *file, const char *folder, bb_dsl_pos *pos);

/* Sets page and pages (0 = unknown), adding the <book> entry if missing. *out is malloc'd. */
bb_status bb_dsl_xml_set_pos(const char *xml, size_t len, const char *file, const char *folder, uint32_t page,
                             uint32_t pages, char **out, size_t *out_len);

/*
 * The page and total to write so that 3DSlibris opens a text book at percent. known_page of known_pages is that
 * place in the book's page cache, or 0 of 0. An existing total is kept, because the bookmarks refer to it.
 * BB_ERR_CONFLICT when there are bookmarks without a total: 3DSlibris must open the book first.
 */
bb_status bb_dsl_place(const bb_dsl_pos *cur, double percent, uint32_t known_page, uint32_t known_pages,
                       uint32_t *page, uint32_t *pages);

/* True and *percent when the saved total can be trusted. */
bool bb_dsl_pos_percent(const bb_dsl_pos *pos, double *percent);

/* ---- small file helpers (through bb_fs) ---- */

/* Whole file into a malloc'd, NUL-terminated buffer (BB_ERR_TOO_BIG above max_bytes). */
bb_status bb_progress_read_file(bb_fs *fs, const char *path, size_t max_bytes, char **data, size_t *len);

/* Writes through "<path>.tmp" and replaces the old file (FAT cannot rename over an existing one). */
bb_status bb_progress_write_file(bb_fs *fs, const char *path, const char *data, size_t len);

#endif
