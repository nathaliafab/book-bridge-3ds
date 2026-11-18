/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_BUFFER_H
#define BB_BUFFER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Growable byte buffer with a hard upper limit (response-size cap). */
typedef struct bb_buf {
    uint8_t *data;
    size_t len;
    size_t cap;
    size_t max;       /* hard limit; writes beyond it fail */
    bool overflow;    /* set when a write was refused      */
} bb_buf;

void bb_buf_init(bb_buf *b, size_t max_bytes);
void bb_buf_free(bb_buf *b);

/*
 * Matches bb_write_fn in http_transport.h: returns the number of bytes
 * consumed. Returning less than len tells the transport to abort.
 */
size_t bb_buf_write(const void *data, size_t len, void *ctx);

/* NUL-terminates in place and returns the data, or NULL on failure. */
const char *bb_buf_cstr(bb_buf *b);

#endif
