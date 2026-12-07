/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_requirements.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef TEST_READDIR_FAILURE
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>

static struct stat incomplete_dir;
static int inject_read_error;
struct dirent *__real_readdir(DIR *dir);
struct dirent *__wrap_readdir(DIR *dir) {
    struct dirent *entry = __real_readdir(dir);
    if (!entry && inject_read_error) {
        struct stat st;
        if (fstat(dirfd(dir), &st) == 0 && st.st_dev == incomplete_dir.st_dev && st.st_ino == incomplete_dir.st_ino)
            errno = EIO;
    }
    return entry;
}
#endif

/* argv: root... ; prints "<status> <present> <expected>" */
int main(int argc, char **argv) {
#ifdef TEST_READDIR_FAILURE
    if (argc > 2 && !strcmp(argv[1], "--fail-scan")) {
        if (stat(argv[2], &incomplete_dir)) return 1;
        inject_read_error = 1;
        argv += 2;
        argc -= 2;
    }
#endif
    if (argc > 1 && !strcmp(argv[1], "--xpmse")) {
        SkyrimXpmseRequirements x;
        if (skyrim_xpmse_requirements((const char *const *)argv + 2, (size_t)(argc - 2), &x)) return 1;
        printf("%u %u %u %u %u %u %u %u\n", x.fnis_hkx32, x.fnis_hkx64, x.fnis_hkx_unknown,
               x.fnis_lists, x.fnis_plugin, x.skse_script, x.nioverride, x.unreadable);
        return 0;
    }
    SkyrimSkyUIRequirements r;
    int e = skyrim_skyui_requirements((const char *const *)argv + 1, (size_t)(argc - 1), &r);
    if (e) { printf("error %d\n", e); return 0; }
    printf("%d %u %u\n", (int)r.status, r.support_present, r.support_expected);
    if (skyrim_skyui_requirements(NULL, 1, &r) == 0 || skyrim_skyui_requirements(NULL, 0, NULL) == 0) return 1;
    return 0;
}
