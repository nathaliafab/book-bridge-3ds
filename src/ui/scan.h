/* SPDX-License-Identifier: LicenseRef-TBD
 * QR scanning screen: shows what the 3DS outer camera sees and waits for a QR code. */
#ifndef BB_SCAN_H
#define BB_SCAN_H

#include <stddef.h>

typedef enum scan_result { SCAN_OK, SCAN_CANCELLED, SCAN_NO_CAMERA } scan_result;

/* On SCAN_OK, text holds what the QR code says. Cancelled by B, START, SELECT or the Cancel button. */
scan_result scan_qr(char *text, size_t text_size);

#endif
