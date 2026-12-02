/* SPDX-License-Identifier: LicenseRef-TBD */
#ifndef BB_NET_POLICY_H
#define BB_NET_POLICY_H

#include <stdbool.h>
#include <stddef.h>

typedef enum bb_net_verdict {
    BB_NET_OK = 0,
    BB_NET_BAD_URL,            /* malformed, not an origin-only URL           */
    BB_NET_BAD_SCHEME,         /* neither http nor https                      */
    BB_NET_HAS_USERINFO,       /* user:pass@host is never accepted            */
    BB_NET_BAD_PORT,
    BB_NET_HOSTNAME_OVER_HTTP, /* plain HTTP needs a literal private IPv4     */
    BB_NET_PUBLIC_IP_OVER_HTTP /* plain HTTP to a non-private address         */
} bb_net_verdict;

/*
 * Plain HTTP carries the API token unencrypted, so it is only allowed to
 * literal private IPv4 addresses (10/8, 172.16/12, 192.168/16, 169.254/16).
 * 127/8 is allowed only when allow_loopback is true (emulator / mock server).
 * HTTPS may go anywhere, but userinfo and bad ports are still rejected.
 * The URL must be an origin: scheme://host[:port][/]
 */
bb_net_verdict bb_net_check_base_url(const char *url, bool allow_loopback);

/* Strict dotted-quad parsing (no leading zeros, no octal/hex tricks). */
bool bb_net_ipv4_is_private(const char *host, bool allow_loopback);

/*
 * Turns text read from a QR code or typed by the user ("https://10.0.0.45:54321/", "http://10.0.0.45:54321",
 * or just "10.0.0.45") into a base URL "<scheme>://<ip>:<port>". The scheme is kept; without one it is
 * https (ZenFM's default), and the port defaults to 54321. Only literal private IPv4 addresses are
 * accepted, like bb_net_check_base_url(). Returns false for anything else.
 */
bool bb_net_base_url_from_text(const char *text, char *out, size_t out_size);

#endif
