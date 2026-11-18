/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_QR_H
#define BB_QR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* QR decoding (wraps third_party/quirc). Frames come from the 3DS camera as RGB565. */
typedef struct bb_qr bb_qr;

bb_qr *bb_qr_new(int width, int height);
void bb_qr_free(bb_qr *q);

/*
 * Looks for a QR code in one frame of width*height RGB565 pixels (the size given to bb_qr_new).
 * On success copies the text into out (NUL-terminated, cut to out_size - 1) and returns true.
 */
bool bb_qr_scan_rgb565(bb_qr *q, const uint16_t *pixels, char *out, size_t out_size);

#endif
