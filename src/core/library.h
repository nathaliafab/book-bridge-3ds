/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_LIBRARY_H
#define BB_LIBRARY_H

#include <stdbool.h>

#include "bb_status.h"
#include "entry.h"

typedef enum bb_sort {
    BB_SORT_NAME = 0,
    BB_SORT_SIZE,
    BB_SORT_DATE
} bb_sort;

/*
 * One line of the merged library: a Kindle item (book or folder) and/or the 3DS copy of it.
 * A Kindle book and a 3DS book are "the same" when the name the downloader would give the Kindle
 * book (sanitised) equals the 3DS file name, ignoring case.
 */
typedef struct bb_row {
    const bb_entry *remote; /* Kindle book or folder, or NULL    */
    const bb_entry *local;  /* the 3DS book, or NULL             */
    bool dir;               /* remote is a folder (never matched) */
} bb_row;

/* out needs remote->count + local->count slots. Returns the number of rows written (unsorted). */
size_t bb_library_merge(const bb_entry_list *remote, const bb_entry_list *local, bb_row *out);

/* Folders first, then by name (case-insensitive for ASCII). */
void bb_library_sort_rows(bb_row *rows, size_t n);

/* "…/Title.sdr" folders hold KOReader's per-book data (reading progress). */
bool bb_name_is_sdr(const char *name);

/* True for paths inside a .sdr folder or under /koreader/ (search noise). */
bool bb_path_is_noise(const char *path);

/* A regular file with an allowed book extension, outside noise paths. */
bool bb_entry_is_book(const bb_entry *e);

/* Keep only books (flat view built from a recursive search). */
void bb_library_filter_books(bb_entry_list *l);

/* Keep books and folders, drop .sdr folders and everything else (folder browsing). */
void bb_library_filter_browse(bb_entry_list *l);

/* Folders first, then by key (name is case-insensitive for ASCII). Stable. */
void bb_library_sort(bb_entry_list *l, bb_sort key);

/* "/a/Title.epub" -> "/a/Title.sdr" (the folder KOReader keeps next to the book). */
bb_status bb_library_sdr_path(const char *book_path, char *out, size_t out_size);

#endif
