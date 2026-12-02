/* SPDX-License-Identifier: LicenseRef-TBD */
#include "bb_status.h"

const char *bb_status_str(bb_status s)
{
    switch (s) {
    case BB_OK:                 return "ok";
    case BB_ERR_INVALID_ARG:    return "invalid argument";
    case BB_ERR_NOMEM:          return "out of memory";
    case BB_ERR_TOO_BIG:        return "data too large";
    case BB_ERR_PARSE:          return "unexpected server response";
    case BB_ERR_POLICY:         return "blocked by security policy";
    case BB_ERR_NETWORK:        return "network error";
    case BB_ERR_UNAUTHORIZED:   return "token invalid or expired";
    case BB_ERR_FORBIDDEN:      return "access denied";
    case BB_ERR_NOT_FOUND:      return "not found";
    case BB_ERR_CONFLICT:       return "already exists";
    case BB_ERR_REMOTE_TOO_LARGE: return "file too large for the server";
    case BB_ERR_RATE_LIMITED:   return "too many attempts, wait a moment";
    case BB_ERR_SERVER:         return "server error";
    case BB_ERR_IO:             return "storage error";
    case BB_ERR_NO_SPACE:       return "not enough free space";
    case BB_ERR_INTEGRITY:      return "file failed verification";
    case BB_ERR_CANCELLED:      return "cancelled";
    case BB_ERR_REDIRECT:       return "server redirected: use its https:// address";
    }
    return "unknown error";
}

const char *bb_status_help(bb_status s)
{
    switch (s) {
    case BB_ERR_NETWORK:
        return "Can't reach the Kindle. Check that ZenFM is running, the address is right, both devices "
               "are on the same Wi-Fi and the Kindle is awake. (https: its certificate may have changed.)";
    case BB_ERR_UNAUTHORIZED:
        return "Token invalid or expired. Create a new one in ZenFM > Settings.";
    case BB_ERR_REDIRECT:
        return "ZenFM wants HTTPS. Tap Edit and enter the address again: https is the default.";
    default:
        return bb_status_str(s);
    }
}

bb_status bb_status_from_http(int code)
{
    if (code >= 200 && code < 300) return BB_OK;
    if (code >= 300 && code < 400) return BB_ERR_REDIRECT;
    switch (code) {
    case 401: return BB_ERR_UNAUTHORIZED;
    case 403: return BB_ERR_FORBIDDEN;
    case 404: return BB_ERR_NOT_FOUND;
    case 409: return BB_ERR_CONFLICT;
    case 412: return BB_ERR_CONFLICT; /* If-None-Match: * on a file that already exists */
    case 413: return BB_ERR_REMOTE_TOO_LARGE;
    case 429: return BB_ERR_RATE_LIMITED;
    default:  return BB_ERR_SERVER;
    }
}
