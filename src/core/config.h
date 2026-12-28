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
#define BB_PIN_LEN 48 /* base64 of a SHA-256 hash (44 characters) + NUL */
#define BB_MAX_RECENT 2

/* A device the user connected to before (the active one lives in bb_config itself). */
typedef struct bb_saved {
    char name[BB_NAME_LEN];
    char base_url[128];
    char token[BB_TOKEN_MAX_LEN + 1];
    char pin[BB_PIN_LEN];     /* pinned public key of an https device ("" = not trusted yet) */
} bb_saved;

/*
 * Saved on the SD card as sdmc:/3ds/bookbridge/config.json. The card is NOT encrypted, so the 3DS app
 * seals this JSON (AES-256-GCM, key tied to the console) before writing it. It holds only revocable
 * personal tokens (the active device's and the saved ones) - never the owner password.
 */
typedef struct bb_config {
    char name[BB_NAME_LEN];    /* label of the active device, e.g. "KOReader at 192.168.0.42" */
    char base_url[128];        /* e.g. http://192.168.0.42:54321                  */
    char token[BB_TOKEN_MAX_LEN + 1];
    char pin[BB_PIN_LEN];      /* pinned public key of the https device: base64(SHA-256(SPKI)), or "" */
    char books_dir[BB_DIR_MAX];  /* 3DS folder, e.g. sdmc:/3ds/3dslibris/book       */
    char reader_dir[BB_DIR_MAX]; /* path on the KOReader device, e.g. /books */
    bb_saved recent[BB_MAX_RECENT]; /* other devices, most recent first */
    int n_recent;
} bb_config;

#define BB_DEFAULT_BOOKS_DIR "sdmc:/3ds/3dslibris/book"
#define BB_DEFAULT_READER_DIR "/" /* the only folder every KOReader device has */

void bb_config_defaults(bb_config *c);

/* "KOReader at <host>" */
void bb_config_label(const char *base_url, char out[BB_NAME_LEN]);

/* Checks URL policy, token charset and both folders. */
bb_status bb_config_validate(const bb_config *c, bool allow_loopback);

bb_status bb_config_parse(const char *json, size_t len, bool allow_loopback, bb_config *out);
bb_status bb_config_serialize(const bb_config *c, char *out, size_t out_size);

/* Moves the active connection into recent[] (replacing an entry with the same address) and clears it. */
void bb_config_stash_active(bb_config *c);

/* Swaps recent[i] with the active connection. If the active one was empty, recent[i] is removed. */
bb_status bb_config_use_recent(bb_config *c, int i);

/* "" or base64 of 32 bytes (44 characters, one '=' at the end). */
bool bb_pin_is_valid(const char *pin);

/* Local folder must be on the SD card and must not climb out of it. */
bool bb_local_dir_is_valid(const char *dir);

#endif
