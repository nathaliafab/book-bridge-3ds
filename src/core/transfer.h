/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_TRANSFER_H
#define BB_TRANSFER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "filename.h"
#include "fs.h"
#include "sha256.h"
#include "zenfm_api.h"

typedef struct bb_transfer_hooks {
    bool (*cancelled)(void *ctx);                          /* may be NULL */
    void (*progress)(int64_t done, int64_t total, void *ctx); /* may be NULL */
    void *ctx;
} bb_transfer_hooks;

typedef struct bb_transfer_opts {
    size_t name_max;            /* default BB_FILENAME_MAX_DEFAULT           */
    int64_t free_margin;        /* keep this much free on the card (bytes)   */
    bool require_checksum;      /* fail closed if the server cannot checksum */
} bb_transfer_opts;

void bb_transfer_opts_default(bb_transfer_opts *o);

/* Lower-case SHA-256 of a local file (used to verify downloads and uploads). */
bb_status bb_transfer_hash_file(bb_fs *fs, const char *path, char hex[BB_SHA256_HEX_LEN]);

/*
 * Downloads remote_path into dest_dir as a sanitised, unique file name.
 *  - writes to "<name>.part" and renames only after every check passes
 *  - resumes an existing .part with a Range request (falls back to a full restart
 *    if the server answers 200 instead of 206)
 *  - checks free space, the final size and the server-side SHA-256
 * On success final_path (NUL-terminated) holds the created file.
 * On BB_ERR_NETWORK / BB_ERR_CANCELLED the .part file is kept so the user can resume.
 */
bb_status bb_transfer_download(bb_api *api, bb_fs *fs, const char *remote_path,
                               int64_t expected_size, const char *dest_dir, const char *server_name,
                               const bb_transfer_opts *opts, const bb_transfer_hooks *hooks,
                               char *final_path, size_t final_path_size);

#endif
