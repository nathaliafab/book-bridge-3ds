/* SPDX-License-Identifier: LicenseRef-TBD
 *
 * Reading progress between the Kindle (KOReader) and the 3DS (3DSlibris).
 *
 *  - KOReader keeps "<Title>.sdr/metadata.<ext>.lua" next to each book, with percent_finished (0..1).
 *  - 3DSlibris keeps only a page number per book, in <base>/3dslibris.xml (1-based), and the total
 *    number of pages of each book in its page cache <base>/cache/epub/<hash>.epc.
 * So progress travels as a fraction of the book: page = percent * pages. Only EPUB is supported.
 *
 * Everything here is portable (no 3DS headers). See tests/unit/test_progress.c.
 */
#ifndef BB_PROGRESS_H
#define BB_PROGRESS_H

#include <stddef.h>
#include <stdint.h>

#include "bb_status.h"
#include "fs.h"
#include "zenfm_api.h"

/* ---- KOReader ---- */

typedef struct bb_kr_meta {
    double percent;     /* percent_finished, 0..1 */
    char title[256];    /* doc_props.title, "" when absent */
} bb_kr_meta;

/* BB_ERR_PARSE when there is no usable percent_finished. */
bb_status bb_kr_parse(const char *lua, size_t len, bb_kr_meta *out);

/* A minimal metadata file for a book that has none yet. Returns its length, 0 if it does not fit. */
size_t bb_kr_build(char *out, size_t cap, double percent);

/* "/a/Title.epub" -> "/a/Title.sdr/metadata.epub.lua" (extension lower-cased). */
bb_status bb_kr_meta_path(const char *book_path, char *out, size_t out_size);

/* Downloads and parses the metadata file. BB_ERR_NOT_FOUND when the Kindle has none. */
bb_status bb_kr_fetch(bb_api *api, const char *meta_path, bb_kr_meta *out);

/*
 * Changes the reading position inside existing KOReader metadata: sets percent_finished and last_percent
 * and drops last_xpointer (KOReader would prefer it over the percentage). Highlights, notes and every
 * other setting stay. *out is malloc'd.
 */
bb_status bb_kr_patch(const char *lua, size_t len, double percent, char **out, size_t *out_len);

/*
 * Makes the Kindle's reading position for a book equal to percent: patches its metadata file, or
 * creates one when the book has none. Existing highlights and settings are kept.
 */
bb_status bb_kr_write(bb_api *api, const char *meta_path, double percent);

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
bb_status bb_dsl_epc_probe(bb_fs *fs, const char *epc_path, const char *title, uint32_t *pages);

/*
 * Same, and also the cache format version (25 = current block cache; older numbers are caches left by
 * old 3DSlibris releases, with other page counts). When a book has several caches, prefer the highest
 * version, then the newest file: an old cache from another layout gives the wrong total.
 */
bb_status bb_dsl_epc_probe_ex(bb_fs *fs, const char *epc_path, const char *title, uint32_t *pages,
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

/* 3dslibris.xml: the page of <book file=".." folder=".."> (0 when it has none), BB_ERR_NOT_FOUND if no such book. */
bb_status bb_dsl_xml_get_page(const char *xml, size_t len, const char *file, const char *folder,
                              uint32_t *page);

/* Sets that page (adding the <book> entry if missing). *out is malloc'd; the caller frees it. */
bb_status bb_dsl_xml_set_page(const char *xml, size_t len, const char *file, const char *folder,
                              uint32_t page, char **out, size_t *out_len);

/* ---- small file helpers (through bb_fs) ---- */

/* Whole file into a malloc'd, NUL-terminated buffer (BB_ERR_TOO_BIG above max_bytes). */
bb_status bb_progress_read_file(bb_fs *fs, const char *path, size_t max_bytes, char **data, size_t *len);

/* Writes through "<path>.tmp" and replaces the old file (FAT cannot rename over an existing one). */
bb_status bb_progress_write_file(bb_fs *fs, const char *path, const char *data, size_t len);

#endif
