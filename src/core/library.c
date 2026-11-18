/* SPDX-License-Identifier: LicenseRef-TBD */
#include "library.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "filename.h"

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int ci_cmp(const char *a, const char *b)
{
    while (*a && *b) {
        char x = lower(*a++), y = lower(*b++);
        if (x != y) return (unsigned char)x < (unsigned char)y ? -1 : 1;
    }
    return (*a == '\0') ? (*b == '\0' ? 0 : -1) : 1;
}

bool bb_name_is_sdr(const char *name)
{
    size_t n = name ? strlen(name) : 0;
    return n > 4 && strcmp(name + n - 4, ".sdr") == 0;
}

bool bb_path_is_noise(const char *path)
{
    if (!path) return true;
    if (strncmp(path, "/koreader/", 10) == 0) return true;
    /* any path component ending in ".sdr" */
    const char *p = path;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t seg = slash ? (size_t)(slash - p) : strlen(p);
        if (slash && seg > 4 && memcmp(p + seg - 4, ".sdr", 4) == 0) return true;
        if (!slash) break;
        p = slash + 1;
    }
    return false;
}

bool bb_entry_is_book(const bb_entry *e)
{
    return e && e->type == BB_ENTRY_FILE && e->name && e->path &&
           bb_filename_ext_allowed(e->name) && !bb_path_is_noise(e->path);
}

static void keep_if(bb_entry_list *l, bool (*pred)(const bb_entry *))
{
    for (size_t i = l->count; i > 0; i--)
        if (!pred(&l->items[i - 1])) bb_entry_list_remove(l, i - 1);
}

static bool is_browse_entry(const bb_entry *e)
{
    if (!e || !e->name || !e->path) return false;
    if (e->type == BB_ENTRY_DIR) return !bb_name_is_sdr(e->name) && !bb_path_is_noise(e->path);
    return bb_entry_is_book(e);
}

void bb_library_filter_books(bb_entry_list *l) { keep_if(l, bb_entry_is_book); }
void bb_library_filter_browse(bb_entry_list *l) { keep_if(l, is_browse_entry); }

static int cmp_entries(const void *pa, const void *pb)
{
    const bb_entry *a = pa, *b = pb;
    bool da = a->type == BB_ENTRY_DIR, db = b->type == BB_ENTRY_DIR;
    if (da != db) return da ? -1 : 1;
    int r = ci_cmp(a->name, b->name);
    if (r != 0) return r;
    return strcmp(a->path, b->path); /* total order => deterministic result */
}

void bb_library_sort(bb_entry_list *l)
{
    if (l->count < 2) return;
    qsort(l->items, l->count, sizeof(bb_entry), cmp_entries);
}

bb_status bb_library_sdr_path(const char *book_path, char *out, size_t out_size)
{
    if (!book_path || !out) return BB_ERR_INVALID_ARG;
    size_t len = strlen(book_path);
    size_t slash = 0;
    for (size_t i = 0; i < len; i++)
        if (book_path[i] == '/') slash = i + 1;
    size_t dot = len;
    for (size_t i = len; i > slash + 1; i--)
        if (book_path[i - 1] == '.') { dot = i - 1; break; }
    if (dot == len) return BB_ERR_INVALID_ARG; /* no extension */
    if (dot + 4 + 1 > out_size) return BB_ERR_TOO_BIG;
    memcpy(out, book_path, dot);
    memcpy(out + dot, ".sdr", 5);
    return BB_OK;
}

static const char *row_name(const bb_row *r) { return r->remote ? r->remote->name : r->local->name; }

size_t bb_library_merge(const bb_entry_list *remote, const bb_entry_list *local, bb_row *out)
{
    typedef char name_key[BB_FILENAME_MAX_DEFAULT + 8];
    size_t n = 0;
    bool *used = calloc(local->count + 1, sizeof *used);
    name_key *lkeys = calloc(local->count + 1, sizeof *lkeys);
    if (!used || !lkeys) {
        free(used);
        free(lkeys);
        return 0;
    }
    /* Both sides are compared in their sanitised form: a long 3DS name that was uploaded to the Kindle
     * is stored there cut to 96 bytes, so the raw names would never match. */
    for (size_t j = 0; j < local->count; j++)
        if (bb_filename_sanitize(local->items[j].name, BB_FILENAME_MAX_DEFAULT, lkeys[j], sizeof lkeys[j]) != BB_OK)
            snprintf(lkeys[j], sizeof lkeys[j], "%.*s", BB_FILENAME_MAX_DEFAULT, local->items[j].name);
    for (size_t i = 0; i < remote->count; i++) {
        const bb_entry *k = &remote->items[i];
        bb_row r = {k, NULL, k->type == BB_ENTRY_DIR};
        name_key key;
        if (!r.dir && bb_filename_sanitize(k->name, BB_FILENAME_MAX_DEFAULT, key, sizeof key) == BB_OK) {
            for (size_t j = 0; j < local->count; j++) {
                if (!used[j] && ci_cmp(key, lkeys[j]) == 0) {
                    r.local = &local->items[j];
                    used[j] = true;
                    break;
                }
            }
        }
        out[n++] = r;
    }
    for (size_t j = 0; j < local->count; j++) {
        if (used[j]) continue;
        bb_row r = {NULL, &local->items[j], false};
        out[n++] = r;
    }
    free(used);
    free(lkeys);
    return n;
}

static int cmp_rows(const void *pa, const void *pb)
{
    const bb_row *a = pa, *b = pb;
    if (a->dir != b->dir) return a->dir ? -1 : 1;
    int r = ci_cmp(row_name(a), row_name(b));
    return r ? r : strcmp(row_name(a), row_name(b));
}

void bb_library_sort_rows(bb_row *rows, size_t n)
{
    if (n > 1) qsort(rows, n, sizeof *rows, cmp_rows);
}
