/* SPDX-License-Identifier: LicenseRef-TBD */
#include <3ds.h>
#include <string.h>

#include "platform.h"
#include "secret.h"

bool bb_platform_keyboard(const char *hint, const char *initial, bool password, char *out,
                          size_t out_size)
{
    if (!out || out_size < 2) return false;
    SwkbdState kb;
    swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, (int)out_size - 1);
    swkbdSetHintText(&kb, hint ? hint : "");
    if (initial) swkbdSetInitialText(&kb, initial);
    if (password) swkbdSetPasswordMode(&kb, SWKBD_PASSWORD_HIDE_DELAY);
    swkbdSetValidation(&kb, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
    SwkbdButton b = swkbdInputText(&kb, out, out_size);
    if (b != SWKBD_BUTTON_CONFIRM) {
        bb_secure_zero(out, out_size);
        return false;
    }
    return true;
}
