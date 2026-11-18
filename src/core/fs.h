/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_FS_H
#define BB_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bb_status.h"

/* Minimal file API the transfer logic needs (sdmc on the 3DS, memory in tests). */
typedef struct bb_fs {
    void *ctx;
    bool (*exists)(void *ctx, const char *path);
    int64_t (*size)(void *ctx, const char *path);                 /* -1 if missing   */
    int64_t (*free_space)(void *ctx, const char *dir);            /* bytes, -1 error */
    bb_status (*open_write)(void *ctx, const char *path, bool append, void **h);
    bb_status (*write)(void *ctx, void *h, const void *data, size_t len);
    bb_status (*open_read)(void *ctx, const char *path, void **h);
    bb_status (*read)(void *ctx, void *h, void *dst, size_t cap, size_t *got);
    void (*close)(void *ctx, void *h);
    bb_status (*rename)(void *ctx, const char *from, const char *to);
    bb_status (*remove)(void *ctx, const char *path);
} bb_fs;

#endif
