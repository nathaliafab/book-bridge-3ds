/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_RELEASE_H
#define BB_RELEASE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bb_status.h"
#include "sha256.h"

#define BB_RELEASE_REPO "nathaliafab/book-bridge-3ds"
#define BB_RELEASE_API_URL "https://api.github.com/repos/" BB_RELEASE_REPO "/releases/latest"
#define BB_RELEASE_ASSET "bookbridge.cia"
#define BB_RELEASE_JSON_MAX (64 * 1024)
#define BB_RELEASE_CIA_MAX (32 * 1024 * 1024)

/* Limits of the version field of a CIA. */
#define BB_VERSION_MAJOR_MAX 63
#define BB_VERSION_MINOR_MAX 63
#define BB_VERSION_MICRO_MAX 15

typedef struct bb_version {
    int major, minor, micro;
} bb_version;

typedef struct bb_release {
    bb_version version;
    uint32_t size;
    char sha256[BB_SHA256_HEX_LEN];
    char url[160];                  /* built from the tag, not taken from the answer */
} bb_release;

bool bb_version_parse(const char *text, bb_version *out);
int bb_version_cmp(bb_version a, bb_version b);

bb_status bb_release_parse(const char *json, size_t len, bb_release *out);

#endif
