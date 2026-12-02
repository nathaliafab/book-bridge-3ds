/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_SHA256_H
#define BB_SHA256_H

#include <stddef.h>
#include <stdint.h>

#define BB_SHA256_DIGEST_LEN 32
#define BB_SHA256_HEX_LEN 65 /* 64 hex chars + NUL */
#define BB_SHA256_B64_LEN 45 /* 44 base64 chars (with the '=') + NUL */

typedef struct bb_sha256 {
    uint32_t state[8];
    uint64_t bit_len;
    uint8_t block[64];
    size_t block_len;
} bb_sha256;

void bb_sha256_init(bb_sha256 *c);
void bb_sha256_update(bb_sha256 *c, const void *data, size_t len);
void bb_sha256_final(bb_sha256 *c, uint8_t out[BB_SHA256_DIGEST_LEN]);

/* Lower-case hex of a digest. out must hold BB_SHA256_HEX_LEN bytes. */
void bb_sha256_to_hex(const uint8_t digest[BB_SHA256_DIGEST_LEN], char out[BB_SHA256_HEX_LEN]);

/* Standard base64 of a digest (what libcurl's "sha256//..." pinned key uses). */
void bb_sha256_to_b64(const uint8_t digest[BB_SHA256_DIGEST_LEN], char out[BB_SHA256_B64_LEN]);

#endif
