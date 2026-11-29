/* SPDX-License-Identifier: GPL-3.0-only
 * Test driver for skyrim_deploy_build without zlib: deploy_exclude_driver <game> <view> <conflicts> <key> <package root>... */
#include "mod_deploy.h"
#include <stdio.h>
int main(int argc, char **argv) {
    char err[512];
    int r = skyrim_deploy_build(argv[1], (const char *const *)argv + 5, (size_t)(argc - 5), argv[2], argv[3], argv[4], err, sizeof err);
    printf("deploy %d %s\n", r, err);
    return 0;
}
