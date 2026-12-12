/* SPDX-License-Identifier: LicenseRef-TBD */
#include "cover.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_SIMD
#define STBI_MAX_DIMENSIONS 65535 /* the real 8192 limit is ours, so that oversized images report BB_ERR_TOO_BIG */
#define STB_IMAGE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#pragma GCC diagnostic ignored "-Wcast-qual"
#include "stb_image.h"
#pragma GCC diagnostic pop

#define COVER_MAX_PIXELS 3000000LL
#define COVER_MAX_SIDE 8192

static bb_status fail_status(void)
{
    const char *why = stbi_failure_reason();
    if (why && strcmp(why, "outofmem") == 0) return BB_ERR_NOMEM;
    return BB_ERR_PARSE;
}

bb_status bb_cover_decode(const uint8_t *data, size_t len, int max_w, int max_h, uint8_t **rgba, int *w, int *h)
{
    if (!data || !rgba || !w || !h || max_w < 1 || max_h < 1) return BB_ERR_INVALID_ARG;
    *rgba = NULL;
    if (len == 0 || len > INT_MAX) return BB_ERR_PARSE;

    int iw = 0, ih = 0, comp = 0;
    if (!stbi_info_from_memory(data, (int)len, &iw, &ih, &comp)) return fail_status();
    if (iw < 1 || ih < 1) return BB_ERR_PARSE;
    if (iw > COVER_MAX_SIDE || ih > COVER_MAX_SIDE || (long long)iw * ih > COVER_MAX_PIXELS) return BB_ERR_TOO_BIG;

    unsigned char *src = stbi_load_from_memory(data, (int)len, &iw, &ih, &comp, 3);
    if (!src) return fail_status();

    int ow = iw, oh = ih;
    if (iw > max_w || ih > max_h) {
        if ((long long)iw * max_h >= (long long)ih * max_w) {
            ow = max_w;
            oh = (int)((long long)ih * max_w / iw);
        } else {
            oh = max_h;
            ow = (int)((long long)iw * max_h / ih);
        }
        if (ow < 1) ow = 1;
        if (oh < 1) oh = 1;
    }

    uint8_t *out = malloc((size_t)ow * (size_t)oh * 4);
    if (!out) {
        stbi_image_free(src);
        return BB_ERR_NOMEM;
    }
    for (int oy = 0; oy < oh; oy++) {
        int y0 = (int)((long long)oy * ih / oh), y1 = (int)((long long)(oy + 1) * ih / oh);
        if (y1 <= y0) y1 = y0 + 1;
        for (int ox = 0; ox < ow; ox++) {
            int x0 = (int)((long long)ox * iw / ow), x1 = (int)((long long)(ox + 1) * iw / ow);
            if (x1 <= x0) x1 = x0 + 1;
            uint32_t r = 0, g = 0, b = 0, n = (uint32_t)(x1 - x0) * (uint32_t)(y1 - y0);
            for (int y = y0; y < y1; y++) {
                const unsigned char *p = src + ((size_t)y * (size_t)iw + (size_t)x0) * 3;
                for (int x = x0; x < x1; x++, p += 3) {
                    r += p[0];
                    g += p[1];
                    b += p[2];
                }
            }
            uint8_t *d = out + ((size_t)oy * (size_t)ow + (size_t)ox) * 4;
            d[0] = (uint8_t)((r + n / 2) / n);
            d[1] = (uint8_t)((g + n / 2) / n);
            d[2] = (uint8_t)((b + n / 2) / n);
            d[3] = 255;
        }
    }
    stbi_image_free(src);
    *rgba = out;
    *w = ow;
    *h = oh;
    return BB_OK;
}
