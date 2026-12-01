/* SPDX-License-Identifier: GPL-3.0-only */
#include "mesh_pack.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 7) return 2;
    SkyrimMeshPack job = {.out_dir = argv[2], .nif_targets = (unsigned)strtoul(argv[3], NULL, 10), .bto_targets = 2,
        .archives = (const char *const *)(argv + 6), .narchives = (size_t)(argc - 6), .threads = 1};
    if (!strcmp(argv[1], "generate")) return skyrim_meshpack_run(&job, NULL) != 0;
    if (strcmp(argv[1], "verify")) return 2;
    printf("%d\n", skyrim_meshpack_verify_existing(&job, strtoull(argv[4], NULL, 10), strtoull(argv[5], NULL, 10)));
    return 0;
}
