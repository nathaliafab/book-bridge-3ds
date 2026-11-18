/* SPDX-License-Identifier: LicenseRef-TBD */
#include "qr.h"

#include <stdlib.h>
#include <string.h>

#include "quirc.h"

struct bb_qr {
    struct quirc *q;
    struct quirc_code code; /* kept here, not on the stack: these two are large */
    struct quirc_data data;
};

bb_qr *bb_qr_new(int width, int height)
{
    if (width <= 0 || height <= 0) return NULL;
    bb_qr *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    b->q = quirc_new();
    if (!b->q || quirc_resize(b->q, width, height) < 0) {
        bb_qr_free(b);
        return NULL;
    }
    return b;
}

void bb_qr_free(bb_qr *b)
{
    if (!b) return;
    if (b->q) quirc_destroy(b->q);
    free(b);
}

bool bb_qr_scan_rgb565(bb_qr *b, const uint16_t *pixels, char *out, size_t out_size)
{
    if (!b || !pixels || !out || out_size == 0) return false;
    int w, h;
    uint8_t *gray = quirc_begin(b->q, &w, &h);
    for (int i = 0; i < w * h; i++) {
        unsigned p = pixels[i];
        unsigned r = (p >> 11) << 3, g = ((p >> 5) & 63) << 2, bl = (p & 31) << 3;
        gray[i] = (uint8_t)((77 * r + 150 * g + 29 * bl) >> 8);
    }
    quirc_end(b->q);

    int count = quirc_count(b->q);
    for (int i = 0; i < count; i++) {
        quirc_extract(b->q, i, &b->code);
        if (quirc_decode(&b->code, &b->data) != QUIRC_SUCCESS) continue;
        size_t len = (size_t)b->data.payload_len;
        if (len > out_size - 1) len = out_size - 1;
        memcpy(out, b->data.payload, len);
        out[len] = '\0';
        return true;
    }
    return false;
}
