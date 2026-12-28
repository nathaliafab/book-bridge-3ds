/* SPDX-License-Identifier: LicenseRef-TBD
 *
 * 3DS-only glue.
 * Nothing in src/core may include this header.
 */
#ifndef BB_PLATFORM_H
#define BB_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>

#include "bb_status.h"
#include "config.h"
#include "entry.h"
#include "fs.h"
#include "http_transport.h"
#include "release.h"

/* Wi-Fi status + socket buffer + libcurl. Call once at start-up, bb_platform_exit() at the end. */
bool bb_platform_init(void);
void bb_platform_exit(void);

/* True when the console reports an active Wi-Fi connection. */
bool bb_platform_wifi_connected(void);

/* libcurl-backed transport (single easy handle, reused). Freed by bb_platform_exit(). */
bb_http_transport *bb_platform_http(void);
void bb_platform_http_cleanup(void);

/*
 * HTTPS to a KOReader device. Its certificate is self-signed, so trust is a pinned public key: base64(SHA-256 of the
 * key), the same format as bb_config.pin. The pin applies to every https request; "" means none, and then
 * https fails closed.
 */
void bb_platform_http_set_pin(const char *pin);

/*
 * First contact with an https device: connects (sending nothing private) and returns the pin of the key it
 * presents, plus a short fingerprint ("47:DE:C4:42:98:FC:1C:14") for the person to read.
 */
#define BB_FP_LEN 32
bb_status bb_platform_probe_pin(const char *base_url, char pin_out[BB_PIN_LEN], char fp_out[BB_FP_LEN],
                                char *why, size_t why_size); /* why: short reason when it fails */

/*
 * Sealing for files on the SD card (AES-256-GCM, key derived from this console's ID and secret seed, so a
 * copy of the card is unreadable elsewhere). out needs plain size + BB_SEAL_OVERHEAD. unseal returns
 * BB_ERR_INTEGRITY for a file sealed on another console or damaged, BB_ERR_PARSE if it is not sealed at all.
 */
#define BB_SEAL_OVERHEAD 32
#define BB_SEAL_MAGIC "BBC1"
bb_status bb_platform_seal(const void *plain, size_t n, void *out, size_t out_cap, size_t *out_n);
bb_status bb_platform_unseal(const void *blob, size_t n, void *out, size_t out_cap, size_t *out_n);

/* SD-card filesystem (sdmc:/). */
bb_fs *bb_platform_fs(void);
bb_status bb_platform_mkdirs(const char *dir); /* like mkdir -p, under sdmc:/ only */

/* In-app update (update_3ds.c). check, download and install block: call them from a worker. */
bool bb_platform_update_supported(void); /* false for the .3dsx */
bb_status bb_platform_update_check(bb_release *out, volatile bool *cancel);
bb_status bb_platform_update_download(const bb_release *rel, volatile bool *cancel, volatile uint32_t *done);
bb_status bb_platform_update_install(volatile uint32_t *done, unsigned long *code);
void bb_platform_update_discard(void);
void bb_platform_update_relaunch(void); /* takes effect when main() returns */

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
