/* SPDX-License-Identifier: LicenseRef-TBD */
#include "entry.h"

#include <stdlib.h>
#include <string.h>

static char *dup_n(const char *s)
{
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

static void entry_free(bb_entry *e)
{
    free(e->name);
    free(e->path);
    e->name = e->path = NULL;
}

void bb_entry_list_init(bb_entry_list *l)
{
    memset(l, 0, sizeof *l);
}

void bb_entry_list_free(bb_entry_list *l)
{
    for (size_t i = 0; i < l->count; i++) entry_free(&l->items[i]);
    free(l->items);
    memset(l, 0, sizeof *l);
}

bb_status bb_entry_list_push(bb_entry_list *l, const char *name, const char *path,
                             bb_entry_type type, int64_t size, const char *mtime, bool hidden)
{
    if (!name || !path) return BB_ERR_INVALID_ARG;
    if (l->count >= BB_MAX_ENTRIES) { l->truncated = true; return BB_ERR_TOO_BIG; }
    if (l->count == l->cap) {
        size_t ncap = l->cap ? l->cap * 2 : 32;
        bb_entry *p = realloc(l->items, ncap * sizeof *p);
        if (!p) return BB_ERR_NOMEM;
        l->items = p;
        l->cap = ncap;
    }
    bb_entry *e = &l->items[l->count];
    memset(e, 0, sizeof *e);
    e->name = dup_n(name);
    e->path = dup_n(path);
    if (!e->name || !e->path) { entry_free(e); return BB_ERR_NOMEM; }
    e->type = type;
    e->size = size;
    e->hidden = hidden;
    if (mtime) {
        strncpy(e->mtime, mtime, BB_MTIME_MAX_LEN - 1);
        e->mtime[BB_MTIME_MAX_LEN - 1] = '\0';
    }
    l->count++;
    return BB_OK;
}

void bb_entry_list_remove(bb_entry_list *l, size_t i)
{
    if (i >= l->count) return;
    entry_free(&l->items[i]);
    memmove(&l->items[i], &l->items[i + 1], (l->count - i - 1) * sizeof(bb_entry));
    l->count--;
}
