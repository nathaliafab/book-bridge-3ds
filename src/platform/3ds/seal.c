/* SPDX-License-Identifier: LicenseRef-TBD
 *
 * Seals small files (the saved connection) so a copy of the SD card does not give away the API tokens.
 *
 * Format: "BBC1" | 12-byte random nonce | 16-byte GCM tag | ciphertext. AES-256-GCM; the key is
 * SHA-256(label | console ID | console secret seed), so only this console can open the file. The magic is
 * authenticated too. This does not protect against code running on the console itself.
 */
#include <3ds.h>
#include <mbedtls/gcm.h>
#include <string.h>

#include "platform.h"
#include "secret.h"
#include "sha256.h"

#define NONCE_LEN 12
#define TAG_LEN 16
#define MAGIC_LEN 4
#define HDR_LEN (MAGIC_LEN + NONCE_LEN + TAG_LEN) /* == BB_SEAL_OVERHEAD */

_Static_assert(HDR_LEN == BB_SEAL_OVERHEAD, "update BB_SEAL_OVERHEAD in platform.h");

/* The console-bound key, and (when nonce != NULL) fresh random bytes from the console's PS service. */
static bool ps_secrets(uint8_t key[BB_SHA256_DIGEST_LEN], uint8_t *nonce)
{
    u32 id = 0;
    u64 seed = 0;
    if (R_FAILED(psInit())) return false;
    bool ok = R_SUCCEEDED(PS_GetDeviceId(&id)) && R_SUCCEEDED(PS_GetLocalFriendCodeSeed(&seed));
    if (ok && nonce) ok = R_SUCCEEDED(PS_GenerateRandomBytes(nonce, NONCE_LEN));
    psExit();
    if (!ok) return false;

    static const char label[] = "bookbridge/config/v1";
    uint8_t id_le[4], seed_le[8];
    for (int i = 0; i < 4; i++) id_le[i] = (uint8_t)(id >> (8 * i));
    for (int i = 0; i < 8; i++) seed_le[i] = (uint8_t)(seed >> (8 * i));
    bb_sha256 c;
    bb_sha256_init(&c);
    bb_sha256_update(&c, label, sizeof label - 1);
    bb_sha256_update(&c, id_le, sizeof id_le);
    bb_sha256_update(&c, seed_le, sizeof seed_le);
    bb_sha256_final(&c, key);
    bb_secure_zero(&c, sizeof c);
    bb_secure_zero(seed_le, sizeof seed_le);
    bb_secure_zero(&seed, sizeof seed);
    return true;
}

bb_status bb_platform_seal(const void *plain, size_t n, void *out, size_t out_cap, size_t *out_n)
{
    if (!plain || !out || !out_n) return BB_ERR_INVALID_ARG;
    if (n > out_cap || out_cap - n < HDR_LEN) return BB_ERR_TOO_BIG;
    uint8_t *o = out;
    uint8_t key[BB_SHA256_DIGEST_LEN];
    memcpy(o, BB_SEAL_MAGIC, MAGIC_LEN);
    if (!ps_secrets(key, o + MAGIC_LEN)) return BB_ERR_IO;

    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    int rc = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (rc == 0)
        rc = mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, n, o + MAGIC_LEN, NONCE_LEN,
                                       (const unsigned char *)BB_SEAL_MAGIC, MAGIC_LEN, plain, o + HDR_LEN,
                                       TAG_LEN, o + MAGIC_LEN + NONCE_LEN);
    mbedtls_gcm_free(&g);
    bb_secure_zero(key, sizeof key);
    if (rc != 0) return BB_ERR_IO;
    *out_n = n + HDR_LEN;
    return BB_OK;
}

bb_status bb_platform_unseal(const void *blob, size_t n, void *out, size_t out_cap, size_t *out_n)
{
    if (!blob || !out || !out_n) return BB_ERR_INVALID_ARG;
    const uint8_t *b = blob;
    if (n < HDR_LEN || memcmp(b, BB_SEAL_MAGIC, MAGIC_LEN) != 0) return BB_ERR_PARSE;
    size_t pn = n - HDR_LEN;
    if (pn > out_cap) return BB_ERR_TOO_BIG;
    uint8_t key[BB_SHA256_DIGEST_LEN];
    if (!ps_secrets(key, NULL)) return BB_ERR_IO;

    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    int rc = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (rc == 0)
        rc = mbedtls_gcm_auth_decrypt(&g, pn, b + MAGIC_LEN, NONCE_LEN, (const unsigned char *)BB_SEAL_MAGIC,
                                      MAGIC_LEN, b + MAGIC_LEN + NONCE_LEN, TAG_LEN, b + HDR_LEN, out);
    mbedtls_gcm_free(&g);
    bb_secure_zero(key, sizeof key);
    if (rc != 0) {
        bb_secure_zero(out, pn); /* nothing half-decrypted is left behind */
        return BB_ERR_INTEGRITY;
    }
    *out_n = pn;
    return BB_OK;
}
