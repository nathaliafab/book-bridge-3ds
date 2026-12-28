/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_FILENAME_H
#define BB_FILENAME_H

#include <stdbool.h>
#include <stddef.h>

#include "bb_status.h"

/* Conservative limit (bytes, extension included) for names written to the SD card. */
#define BB_FILENAME_MAX_DEFAULT 96

/*
 * Turns a server-supplied name into something safe to create on a FAT32 SD card:
 *  - keeps only the part after the last '/' or '\'
 *  - replaces control characters, invalid UTF-8 and  < > : " / \ | ? *  with '_'
 *  - strips leading/trailing spaces and dots, prefixes Windows-reserved names
 *  - truncates to max_bytes without cutting a UTF-8 sequence and keeps the extension
 * out_size must be greater than max_bytes. Returns BB_ERR_INVALID_ARG if nothing usable is left.
 */
bb_status bb_filename_sanitize(const char *in, size_t max_bytes, char *out, size_t out_size);

/* The formats that both KOReader and 3DSlibris open. TEXT is laid out again on each device; PAGES has fixed pages. */
typedef enum bb_book_kind { BB_BOOK_NONE, BB_BOOK_TEXT, BB_BOOK_PAGES } bb_book_kind;
bb_book_kind bb_book_kind_of(const char *name);
bool bb_filename_ext_allowed(const char *name);

/* Length of the name without its extension; ".fb2.zip" counts as one extension. */
size_t bb_filename_stem_len(const char *name);

typedef bool (*bb_exists_fn)(const char *name, void *ctx);

/*
 * If exists(name) is true, rewrites name to "stem (1).ext", "stem (2).ext", ...
 * so an existing file is never overwritten. Fails with BB_ERR_CONFLICT after 99 tries.
 */
bb_status bb_filename_make_unique(char *name, size_t name_size, size_t max_bytes,
                                  bb_exists_fn exists, void *ctx);

#endif
