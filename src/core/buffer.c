/* SPDX-License-Identifier: LicenseRef-TBD */
#include "buffer.h"

#include <stdlib.h>
#include <string.h>

void bb_buf_init(bb_buf *b, size_t max_bytes)
{
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    b->max = max_bytes;
    b->overflow = false;
}

void bb_buf_free(bb_buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

static bool reserve(bb_buf *b, size_t want)
{
    if (want <= b->cap) return true;
    size_t cap = b->cap ? b->cap : 1024;
    while (cap < want) {
        if (cap > SIZE_MAX / 2) return false;
        cap *= 2;
    }
    uint8_t *p = realloc(b->data, cap);
    if (!p) return false;
    b->data = p;
    b->cap = cap;
    return true;
}

size_t bb_buf_write(const void *data, size_t len, void *ctx)
{
    bb_buf *b = (bb_buf *)ctx;
    if (len == 0) return 0;
    /* +1 keeps room for the terminating NUL added by bb_buf_cstr(). */
    if (len > b->max || b->len > b->max - len) {
        b->overflow = true;
        return 0;
    }
    if (!reserve(b, b->len + len + 1)) return 0;
    memcpy(b->data + b->len, data, len);
    b->len += len;
    return len;
}

const char *bb_buf_cstr(bb_buf *b)
{
    if (!reserve(b, b->len + 1)) return NULL;
    b->data[b->len] = '\0';
    return (const char *)b->data;
}
