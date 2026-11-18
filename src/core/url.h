/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_URL_H
#define BB_URL_H

#include <stdbool.h>
#include <stddef.h>

#include "bb_status.h"

#define BB_PATH_MAX_LEN 1024

/*
 * Percent-encodes every byte except RFC 3986 "unreserved" characters
 * (A-Z a-z 0-9 - . _ ~) and, when keep_slash is true, '/'.
 * Returns the encoded length (excluding NUL) or -1 if it does not fit.
 * out is always NUL-terminated when out_size > 0.
 */
int bb_url_encode(const char *in, bool keep_slash, char *out, size_t out_size);

/*
 * A remote path must start with '/', contain no control characters and no
 * "." or ".." segments, and stay within BB_PATH_MAX_LEN.
 */
bool bb_path_is_valid(const char *path);

/*
 * "<dir>/<name>" with exactly one slash. dir must be a valid remote path; name must be a single
 * segment (no '/', not "." or ".."). Returns BB_ERR_INVALID_ARG or BB_ERR_TOO_BIG on failure.
 */
bb_status bb_path_join(const char *dir, const char *name, char *out, size_t out_size);

/*
 * Builds  <base><endpoint>[?path=<encoded path>][&<extra_query>]
 * - base must not end with a path other than "/" (a trailing '/' is dropped)
 * - extra_query must already be encoded by the caller (use bb_url_encode)
 */
bb_status bb_url_build(const char *base, const char *endpoint, const char *path,
                       const char *extra_query, char *out, size_t out_size);

#endif
