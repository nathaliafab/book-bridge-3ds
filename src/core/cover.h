/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_COVER_H
#define BB_COVER_H

#include <stddef.h>
#include <stdint.h>

#include "bb_status.h"

/* Decodes a JPEG or PNG and box-downscales it to fit max_w x max_h (keeping aspect, never upscaling).
 * *rgba is malloc'd, 4 bytes per pixel (alpha 255). Returns BB_OK, BB_ERR_PARSE for unreadable data,
 * BB_ERR_TOO_BIG when the image has more than 3,000,000 pixels or a side over 8192, BB_ERR_NOMEM if
 * allocation fails. */
bb_status bb_cover_decode(const uint8_t *data, size_t len, int max_w, int max_h, uint8_t **rgba, int *w, int *h);

#endif
