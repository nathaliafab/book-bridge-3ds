/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_STATUS_H
#define BB_STATUS_H

/* Result codes shared by every core module. */
typedef enum bb_status {
    BB_OK = 0,
    BB_ERR_INVALID_ARG,     /* caller passed something unusable            */
    BB_ERR_NOMEM,           /* allocation failed                           */
    BB_ERR_TOO_BIG,         /* local limit exceeded (buffer, JSON, ...)    */
    BB_ERR_PARSE,           /* server/config data is malformed             */
    BB_ERR_POLICY,          /* refused by a security policy                */
    BB_ERR_NETWORK,         /* could not talk to the server                */
    BB_ERR_UNAUTHORIZED,    /* HTTP 401                                    */
    BB_ERR_FORBIDDEN,       /* HTTP 403                                    */
    BB_ERR_NOT_FOUND,       /* HTTP 404                                    */
    BB_ERR_CONFLICT,        /* HTTP 409 (e.g. file already exists)         */
    BB_ERR_REMOTE_TOO_LARGE,/* HTTP 413                                    */
    BB_ERR_RATE_LIMITED,    /* HTTP 429                                    */
    BB_ERR_SERVER,          /* other HTTP 4xx/5xx                          */
    BB_ERR_IO,              /* local filesystem error                      */
    BB_ERR_NO_SPACE,        /* not enough free space on the SD card        */
    BB_ERR_INTEGRITY,       /* size or checksum mismatch                   */
    BB_ERR_CANCELLED,       /* user cancelled                              */
    BB_ERR_REDIRECT         /* HTTP 3xx (ZenFM redirecting HTTP to HTTPS)  */
} bb_status;

/* Short, stable, user-facing-safe description. Never contains secrets. */
const char *bb_status_str(bb_status s);

/*
 * Longer text for the errors a beginner hits while connecting, saying what to do about them.
 * Falls back to bb_status_str(). Never contains secrets.
 */
const char *bb_status_help(bb_status s);

/* Maps an HTTP status code to a bb_status (2xx -> BB_OK). */
bb_status bb_status_from_http(int http_status);

#endif
