/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_ENTRY_H
#define BB_ENTRY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bb_status.h"

#define BB_NAME_MAX_LEN 255
#define BB_MTIME_MAX_LEN 32
#define BB_MAX_ENTRIES 2000

typedef enum bb_entry_type {
    BB_ENTRY_FILE = 0,
    BB_ENTRY_DIR,
    BB_ENTRY_OTHER /* symlink, special */
} bb_entry_type;

/* One file or folder reported by the server. Strings are owned by the entry. */
typedef struct bb_entry {
    char *name;
    char *path;                 /* always the server-provided path, never rebuilt */
    bb_entry_type type;
    int64_t size;
    char mtime[BB_MTIME_MAX_LEN];
    bool hidden;
} bb_entry;

typedef struct bb_entry_list {
    bb_entry *items;
    size_t count;
    size_t cap;
    bool truncated;             /* server or local cap cut the list short   */
    size_t skipped;             /* malformed entries that were ignored      */
} bb_entry_list;

void bb_entry_list_init(bb_entry_list *l);
void bb_entry_list_free(bb_entry_list *l);

/* Copies name and path into the list. */
bb_status bb_entry_list_push(bb_entry_list *l, const char *name, const char *path,
                             bb_entry_type type, int64_t size, const char *mtime, bool hidden);

/* Removes element i (frees its strings), keeping order. */
void bb_entry_list_remove(bb_entry_list *l, size_t i);

#endif
