/* SPDX-License-Identifier: LicenseRef-TBD */
#include "secret.h"

#include <string.h>

void bb_secure_zero(void *p, size_t n)
{
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

bool bb_token_is_valid(const char *token)
{
    if (!token) return false;
    size_t n = 0;
    for (; token[n] != '\0'; n++) {
        unsigned char c = (unsigned char)token[n];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                  c == '.' || c == '~';
        if (!ok) return false;
        if (n >= BB_TOKEN_MAX_LEN) return false;
    }
    return n >= BB_TOKEN_MIN_LEN;
}
