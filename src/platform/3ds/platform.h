/* SPDX-License-Identifier: LicenseRef-TBD
 *
 * 3DS-only glue.
 * Nothing in src/core may include this header.
 */
#ifndef BB_PLATFORM_H
#define BB_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>

#include "entry.h"
#include "fs.h"
#include "http_transport.h"

/* Wi-Fi status + socket buffer + libcurl. Call once at start-up, bb_platform_exit() at the end. */
bool bb_platform_init(void);
void bb_platform_exit(void);

/* True when the console reports an active Wi-Fi connection. */
bool bb_platform_wifi_connected(void);

/* libcurl-backed transport (single easy handle, reused). Freed by bb_platform_exit(). */
bb_http_transport *bb_platform_http(void);
void bb_platform_http_cleanup(void);

/* SD-card filesystem (sdmc:/). */
bb_fs *bb_platform_fs(void);
bb_status bb_platform_mkdirs(const char *dir); /* like mkdir -p, under sdmc:/ only */

/* Shutdown safety nets (see exit.c): call bb_exit_watchdog() right before cleanup starts. */
void bb_exit_watchdog(void);
void bb_exit_log(const char *msg); /* appends one line to sdmc:/3ds/bookbridge/exit.log */

/* Lists one SD folder (no recursion, skips dot files). entry.path is the full sdmc:/ path. */
bb_status bb_platform_list_dir(const char *dir, bb_entry_list *out);

/* Last-modified time of an SD file or folder (seconds), -1 if it cannot be read. */
int64_t bb_platform_mtime(const char *path);

/* System software keyboard. Returns false if the user cancelled. */
bool bb_platform_keyboard(const char *hint, const char *initial, bool password, char *out,
                          size_t out_size);

#endif
