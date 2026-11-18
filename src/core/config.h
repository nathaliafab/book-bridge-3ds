/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_CONFIG_H
#define BB_CONFIG_H

#include <stdbool.h>
#include <stddef.h>

#include "bb_status.h"
#include "secret.h"

#define BB_CONFIG_VERSION 1
#define BB_CONFIG_MAX_BYTES 4096
#define BB_DIR_MAX 160

#define BB_NAME_LEN 32
#define BB_MAX_RECENT 2

/* A Kindle the user connected to before (the active one lives in bb_config itself). */
typedef struct bb_saved {
    char name[BB_NAME_LEN];
    char base_url[128];
    char token[BB_TOKEN_MAX_LEN + 1];
} bb_saved;

/*
 * Stored on the SD card as sdmc:/3ds/bookbridge/config.json. The card is NOT encrypted, so the file
 * holds only revocable personal tokens (the active Kindle's and the saved ones) - never the owner password.
 */
typedef struct bb_config {
    char name[BB_NAME_LEN];    /* label of the active Kindle, e.g. "Kindle at 192.168.0.42" */
    char base_url[128];        /* e.g. http://192.168.0.42:54321                  */
    char token[BB_TOKEN_MAX_LEN + 1];
    char books_dir[BB_DIR_MAX];  /* 3DS folder, e.g. sdmc:/3ds/3dslibris/book       */
    char kindle_dir[BB_DIR_MAX]; /* path on the Kindle, e.g. /documents/Downloads/books */
    bb_saved recent[BB_MAX_RECENT]; /* other Kindles, most recent first */
    int n_recent;
} bb_config;

#define BB_DEFAULT_BOOKS_DIR "sdmc:/3ds/3dslibris/book"
#define BB_DEFAULT_KINDLE_DIR "/documents"

void bb_config_defaults(bb_config *c);

/* Checks URL policy, token charset and both folders. */
bb_status bb_config_validate(const bb_config *c, bool allow_loopback);

bb_status bb_config_parse(const char *json, size_t len, bool allow_loopback, bb_config *out);
bb_status bb_config_serialize(const bb_config *c, char *out, size_t out_size);

/* Moves the active connection into recent[] (replacing an entry with the same address) and clears it. */
void bb_config_stash_active(bb_config *c);

/* Swaps recent[i] with the active connection. If the active one was empty, recent[i] is removed. */
bb_status bb_config_use_recent(bb_config *c, int i);

/* Local folder must be on the SD card and must not climb out of it. */
bool bb_local_dir_is_valid(const char *dir);

#endif
