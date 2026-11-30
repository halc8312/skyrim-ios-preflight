/* SPDX-License-Identifier: GPL-3.0-only
 * Test driver for mesh_pack: mesh_pack_cli <out_dir> <state|-> <nif_targets> <bto_targets> <threads> <stop_after|0> <archive>...
 * Prints one "key=value" result line. Also: mesh_pack_cli estimate <archive>... */
#include "bsa_classic.h"
#include "mesh_pack.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t stop_after;
static int progress(void *ctx, size_t done, size_t total, const char *path) {
    (void)ctx; (void)total; (void)path;
    return stop_after && done >= stop_after;
}

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "estimate")) {
        printf("estimate=%llu\n", (unsigned long long)skyrim_meshpack_estimate((const char *const *)(argv + 2), (size_t)argc - 2));
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "list")) {   /* mesh_pack_cli list <archive>: one member name per line */
        SkyrimBsa *bsa = NULL;
        const int rc = skyrim_bsa_open(argv[2], &bsa);
        printf("open=%d\n", rc);
        if (rc) return 1;
        for (size_t i = 0; i < skyrim_bsa_count(bsa); ++i) printf("%s\n", skyrim_bsa_name(bsa, i));
        skyrim_bsa_close(bsa);
        return 0;
    }
    if (argc < 8) return 2;
    SkyrimMeshPack job;
    memset(&job, 0, sizeof job);
    job.out_dir = argv[1];
    job.state_path = strcmp(argv[2], "-") ? argv[2] : NULL;
    job.nif_targets = (unsigned)strtoul(argv[3], NULL, 10);
    job.bto_targets = (unsigned)strtoul(argv[4], NULL, 10);
    job.threads = (unsigned)strtoul(argv[5], NULL, 10);
    stop_after = (size_t)strtoul(argv[6], NULL, 10);
    job.archives = (const char *const *)(argv + 7);
    job.narchives = (size_t)argc - 7;
    job.progress = progress;
    SkyrimMeshPackResult r;
    const int rc = skyrim_meshpack_run(&job, &r);
    printf("rc=%d files=%zu done=%zu written=%zu unchanged=%zu rejected=%zu unreadable=%zu resumed=%zu cancelled=%d bytes=%llu\n",
           rc, r.files, r.done, r.written, r.unchanged, r.rejected, r.unreadable, r.resumed, r.cancelled, (unsigned long long)r.bytes_written);
    return rc ? 1 : 0;
}
