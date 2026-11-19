/* SPDX-License-Identifier: LicenseRef-TBD */
#include <3ds.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "config.h"
#include "platform.h"

static bool f_exists(void *c, const char *p)
{
    (void)c;
    struct stat st;
    return stat(p, &st) == 0;
}

static int64_t f_size(void *c, const char *p)
{
    (void)c;
    struct stat st;
    return stat(p, &st) == 0 ? (int64_t)st.st_size : -1;
}

static int64_t f_free(void *c, const char *dir)
{
    (void)c;
    (void)dir;
    FS_ArchiveResource res;
    if (R_FAILED(FSUSER_GetArchiveResource(&res, SYSTEM_MEDIATYPE_SD))) return -1;
    return (int64_t)res.clusterSize * (int64_t)res.freeClusters;
}

static bb_status f_open_write(void *c, const char *p, bool append, void **h)
{
    (void)c;
    FILE *f = fopen(p, append ? "ab" : "wb");
    if (!f) return BB_ERR_IO;
    *h = f;
    return BB_OK;
}

static bb_status f_write(void *c, void *h, const void *d, size_t n)
{
    (void)c;
    return fwrite(d, 1, n, (FILE *)h) == n ? BB_OK : BB_ERR_IO;
}

static bb_status f_open_read(void *c, const char *p, void **h)
{
    (void)c;
    FILE *f = fopen(p, "rb");
    if (!f) return BB_ERR_IO;
    *h = f;
    return BB_OK;
}

static bb_status f_read(void *c, void *h, void *dst, size_t cap, size_t *got)
{
    (void)c;
    *got = fread(dst, 1, cap, (FILE *)h);
    return (*got == 0 && ferror((FILE *)h)) ? BB_ERR_IO : BB_OK;
}

static void f_close(void *c, void *h)
{
    (void)c;
    fclose((FILE *)h);
}

static bb_status f_rename(void *c, const char *from, const char *to)
{
    (void)c;
    if (f_exists(NULL, to)) return BB_ERR_CONFLICT; /* never replace silently */
    return rename(from, to) == 0 ? BB_OK : BB_ERR_IO;
}

static bb_status f_remove(void *c, const char *p)
{
    (void)c;
    return unlink(p) == 0 ? BB_OK : BB_ERR_IO;
}

static bb_fs g_fs = {NULL, f_exists, f_size, f_free, f_open_write, f_write, f_open_read,
                     f_read, f_close, f_rename, f_remove};

bb_fs *bb_platform_fs(void) { return &g_fs; }

bb_status bb_platform_mkdirs(const char *dir)
{
    if (!dir || strncmp(dir, "sdmc:/", 6) != 0) return BB_ERR_INVALID_ARG;
    char tmp[256];
    size_t len = strlen(dir);
    if (len >= sizeof tmp) return BB_ERR_TOO_BIG;
    memcpy(tmp, dir, len + 1);
    for (size_t i = 6; i <= len; i++) {
        if (tmp[i] == '/' || tmp[i] == '\0') {
            char saved = tmp[i];
            tmp[i] = '\0';
            if (mkdir(tmp, 0777) != 0 && errno != EEXIST) return BB_ERR_IO;
            tmp[i] = saved;
        }
    }
    return BB_OK;
}

bb_status bb_platform_list_dir(const char *dir, bb_entry_list *out)
{
    if (!dir || !out || strncmp(dir, "sdmc:/", 6) != 0) return BB_ERR_INVALID_ARG;
    DIR *d = opendir(dir);
    if (!d) return BB_ERR_IO;
    bb_status r = BB_OK;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' || strlen(de->d_name) > BB_NAME_MAX_LEN) continue;
        char path[BB_DIR_MAX + BB_NAME_MAX_LEN + 2];
        if (snprintf(path, sizeof path, "%s/%s", dir, de->d_name) >= (int)sizeof path) continue;
        struct stat st;
        if (stat(path, &st) != 0) continue;
        r = bb_entry_list_push(out, de->d_name, path, S_ISDIR(st.st_mode) ? BB_ENTRY_DIR : BB_ENTRY_FILE,
                               (int64_t)st.st_size, NULL, false);
        if (r != BB_OK) break;
    }
    closedir(d);
    return r == BB_ERR_TOO_BIG ? BB_OK : r; /* list->truncated is already set */
}

int64_t bb_platform_mtime(const char *path)
{
    struct stat st;
    return (path && stat(path, &st) == 0) ? (int64_t)st.st_mtime : -1;
}
