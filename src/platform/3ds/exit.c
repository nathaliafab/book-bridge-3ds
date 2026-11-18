/* SPDX-License-Identifier: LicenseRef-TBD
 *
 * Shutdown helpers. Closing the app once hung on a real 3DS ("closing..." forever, power cycle
 * needed). Two safety nets, both only used while shutting down:
 *  - bb_exit_watchdog(): a second thread that ends the process if cleanup takes over 4 seconds;
 *  - bb_exit_log(): one line per cleanup stage in sdmc:/3ds/bookbridge/exit.log, so if it ever
 *    hangs again the LAST line says which step it was stuck in.
 */
#include <3ds.h>
#include <stdio.h>

#include "platform.h"

#define GRACE_NS 4000000000LL
#define LOG_DIR "sdmc:/3ds/bookbridge"
#define LOG_PATH LOG_DIR "/exit.log"

void bb_exit_log(const char *msg)
{
    static bool first = true;
    if (first) (void)bb_platform_mkdirs(LOG_DIR);
    FILE *f = fopen(LOG_PATH, first ? "wb" : "ab"); /* the first line of a run starts a fresh file */
    first = false;
    if (!f) return;
    fprintf(f, "%llu ms  %s\n", (unsigned long long)osGetTime(), msg);
    fclose(f);
}

static void watchdog(void *arg)
{
    (void)arg;
    svcSleepThread(GRACE_NS);
    bb_exit_log("watchdog: cleanup took too long, ending the process");
    svcExitProcess();
}

void bb_exit_watchdog(void)
{
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    if (prio > 0x19) prio--; /* a slightly higher priority, so it still runs if the main thread spins */
    threadCreate(watchdog, NULL, 8 * 1024, prio, -1, true);
}
