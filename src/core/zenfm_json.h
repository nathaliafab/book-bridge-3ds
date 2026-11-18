/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_ZENFM_JSON_H
#define BB_ZENFM_JSON_H

#include <stddef.h>
#include <stdint.h>

#include "bb_status.h"
#include "entry.h"

/*
 * Everything the server sends is untrusted. These parsers enforce hard limits
 * (input size, entry count, string lengths) and never trust a field's type.
 * Build with -DCJSON_NESTING_LIMIT=32 so nesting depth is bounded on the 3DS's small stack.
 */
#define BB_JSON_MAX_BYTES (512u * 1024u)

/* /health  ->  {"status":"ok","version":"1.2.2"} */
bb_status bb_json_parse_health(const char *json, size_t len, char *version, size_t version_size);

/* /api/v1/files and /api/v1/search  ->  {"entries":[...], ...} */
bb_status bb_json_parse_listing(const char *json, size_t len, bb_entry_list *out);

/* /api/v1/usage  ->  {"used":N,"total":N} */
bb_status bb_json_parse_usage(const char *json, size_t len, int64_t *used, int64_t *total);

/* /api/v1/files/checksum  ->  {"algorithm":"sha256","value":"<64 hex>"} */
bb_status bb_json_parse_checksum_sha256(const char *json, size_t len, char hex[65]);

/* POST /api/v1/session  ->  {"csrfToken":"..."} */
bb_status bb_json_parse_csrf(const char *json, size_t len, char *csrf, size_t csrf_size);

/* POST /api/v1/tokens  ->  {"token":"..."}; the token is validated before being returned. */
bb_status bb_json_parse_token(const char *json, size_t len, char *token, size_t token_size);

/* Request bodies. Strings are escaped; output is always NUL-terminated on success. */
bb_status bb_json_build_login(const char *password, char *out, size_t out_size);
bb_status bb_json_build_create_token(const char *name, long expires_in_seconds, char *out,
                                     size_t out_size);

/* JSON string escaping (without the surrounding quotes). */
bb_status bb_json_escape(const char *in, char *out, size_t out_size);

#endif
