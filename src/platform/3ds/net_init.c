/* SPDX-License-Identifier: LicenseRef-TBD */
#include <3ds.h>
#include <curl/curl.h>
#include <malloc.h>

#include "platform.h"

#define SOC_BUFFER_SIZE 0x100000 /* 1 MiB, must be 0x1000-aligned */

static u32 *g_soc_buffer;
static bool g_acu_ready;

bool bb_platform_init(void)
{
    g_acu_ready = R_SUCCEEDED(acInit());
    g_soc_buffer = memalign(0x1000, SOC_BUFFER_SIZE);
    if (!g_soc_buffer) return false;
    if (R_FAILED(socInit(g_soc_buffer, SOC_BUFFER_SIZE))) {
        free(g_soc_buffer);
        g_soc_buffer = NULL;
        return false;
    }
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        socExit();
        free(g_soc_buffer);
        g_soc_buffer = NULL;
        return false;
    }
    return true;
}

void bb_platform_exit(void)
{
    bb_exit_log("platform: closing the HTTP handle");
    bb_platform_http_cleanup();
    /* curl_global_cleanup() is skipped on purpose: the process is ending anyway, and it is one of
     * the calls that could block here. */
    bb_exit_log("platform: socExit");
    if (g_soc_buffer) {
        socExit();
        free(g_soc_buffer);
        g_soc_buffer = NULL;
    }
    bb_exit_log("platform: acExit");
    if (g_acu_ready) acExit();
    bb_exit_log("platform: done");
}

bool bb_platform_wifi_connected(void)
{
    u32 status = 0;
    if (!g_acu_ready || R_FAILED(ACU_GetWifiStatus(&status))) return false;
    return status != 0;
}
