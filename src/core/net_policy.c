/* SPDX-License-Identifier: LicenseRef-TBD */
#include "net_policy.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* Parses exactly four decimal octets. Returns false on anything unusual. */
static bool parse_ipv4(const char *s, size_t len, unsigned o[4])
{
    size_t i = 0;
    for (int part = 0; part < 4; part++) {
        size_t start = i;
        unsigned v = 0;
        while (i < len && s[i] >= '0' && s[i] <= '9') {
            v = v * 10 + (unsigned)(s[i] - '0');
            if (v > 255) return false;
            i++;
        }
        size_t digits = i - start;
        if (digits == 0 || digits > 3) return false;
        if (digits > 1 && s[start] == '0') return false; /* no leading zeros */
        o[part] = v;
        if (part < 3) {
            if (i >= len || s[i] != '.') return false;
            i++;
        }
    }
    return i == len;
}

static bool private_range(const unsigned o[4], bool allow_loopback)
{
    if (o[0] == 10) return true;
    if (o[0] == 172 && o[1] >= 16 && o[1] <= 31) return true;
    if (o[0] == 192 && o[1] == 168) return true;
    if (o[0] == 169 && o[1] == 254) return true;
    if (allow_loopback && o[0] == 127) return true;
    return false;
}

bool bb_net_ipv4_is_private(const char *host, bool allow_loopback)
{
    unsigned o[4];
    if (!host || !parse_ipv4(host, strlen(host), o)) return false;
    return private_range(o, allow_loopback);
}

bb_net_verdict bb_net_check_base_url(const char *url, bool allow_loopback)
{
    if (!url) return BB_NET_BAD_URL;
    bool https;
    const char *p;
    if (strncmp(url, "http://", 7) == 0) { https = false; p = url + 7; }
    else if (strncmp(url, "https://", 8) == 0) { https = true; p = url + 8; }
    else return BB_NET_BAD_SCHEME;

    /* authority runs until the end or the first '/' */
    const char *end = p;
    while (*end != '\0' && *end != '/') {
        unsigned char c = (unsigned char)*end;
        if (c <= 0x20 || c == 0x7f || c == '?' || c == '#' || c == '\\') return BB_NET_BAD_URL;
        if (c == '@') return BB_NET_HAS_USERINFO;
        end++;
    }
    /* origin only: nothing, or a single trailing slash */
    if (*end == '/' && end[1] != '\0') return BB_NET_BAD_URL;
    if (end == p) return BB_NET_BAD_URL;

    const char *host = p;
    size_t host_len = (size_t)(end - p);
    if (host[0] == '[') {
        /* IPv6 literals are not supported over HTTP, and not needed for HTTPS here. */
        return https ? BB_NET_BAD_URL : BB_NET_HOSTNAME_OVER_HTTP;
    }
    const char *colon = memchr(host, ':', host_len);
    if (colon) {
        const char *port = colon + 1;
        size_t port_len = (size_t)(end - port);
        if (port_len == 0 || port_len > 5) return BB_NET_BAD_PORT;
        unsigned long v = 0;
        for (size_t i = 0; i < port_len; i++) {
            if (port[i] < '0' || port[i] > '9') return BB_NET_BAD_PORT;
            v = v * 10 + (unsigned long)(port[i] - '0');
        }
        if (v == 0 || v > 65535) return BB_NET_BAD_PORT;
        host_len = (size_t)(colon - host);
    }
    if (host_len == 0) return BB_NET_BAD_URL;

    if (https) return BB_NET_OK;

    unsigned o[4];
    if (!parse_ipv4(host, host_len, o)) return BB_NET_HOSTNAME_OVER_HTTP;
    if (!private_range(o, allow_loopback)) return BB_NET_PUBLIC_IP_OVER_HTTP;
    return BB_NET_OK;
}

bool bb_net_base_url_from_text(const char *text, char *out, size_t out_size)
{
    if (!text || !out || out_size < 32) return false;
    while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') text++;
    const char *p = strstr(text, "://");
    p = p ? p + 3 : text;
    const char *end = p;
    while (*end && *end != ':' && *end != '/' && *end != '?' && *end != '#') end++;
    size_t host_len = (size_t)(end - p);
    if (host_len == 0 || host_len > 15) return false;
    char host[16];
    memcpy(host, p, host_len);
    host[host_len] = '\0';
    if (!bb_net_ipv4_is_private(host, false)) return false;

    long port = 54321;
    if (*end == ':') {
        port = 0;
        int digits = 0;
        const char *q = end + 1;
        for (; *q >= '0' && *q <= '9' && digits < 6; q++, digits++) port = port * 10 + (*q - '0');
        if (digits == 0 || digits > 5 || port < 1 || port > 65535) return false;
        if (*q != '\0' && *q != '/' && *q != '?' && *q != '#') return false; /* "80xyz" is not port 80 */
    }
    int n = snprintf(out, out_size, "http://%s:%ld", host, port);
    if (n < 0 || (size_t)n >= out_size) return false;
    return bb_net_check_base_url(out, false) == BB_NET_OK;
}

const char *bb_net_verdict_str(bb_net_verdict v)
{
    switch (v) {
    case BB_NET_OK:                   return "ok";
    case BB_NET_BAD_URL:              return "invalid address";
    case BB_NET_BAD_SCHEME:           return "address must start with http:// or https://";
    case BB_NET_HAS_USERINFO:         return "address must not contain a username or password";
    case BB_NET_BAD_PORT:             return "invalid port";
    case BB_NET_HOSTNAME_OVER_HTTP:   return "plain HTTP needs an IP address like 192.168.0.10";
    case BB_NET_PUBLIC_IP_OVER_HTTP:  return "plain HTTP is only allowed on your home network";
    }
    return "invalid address";
}
