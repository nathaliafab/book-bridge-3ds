/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_SECRET_H
#define BB_SECRET_H

#include <stdbool.h>
#include <stddef.h>

#define BB_TOKEN_MIN_LEN 8
#define BB_TOKEN_MAX_LEN 255

/* Overwrites memory in a way the compiler may not optimise away. */
void bb_secure_zero(void *p, size_t n);

/*
 * A token is placed into an HTTP header, so it must never contain anything
 * that could inject another header (CR, LF, spaces, ...). Only URL-safe
 * characters are accepted: A-Z a-z 0-9 '-' '_' '.' '~'.
 */
bool bb_token_is_valid(const char *token);


#endif
