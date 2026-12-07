/* SPDX-License-Identifier: GPL-3.0-only
 * Test driver for mesh_pack: mesh_pack_cli <out_dir> <state|-> <nif_targets> <bto_targets> <threads> <stop_after|0> <archive>...
 * Prints one "key=value" result line. Also: mesh_pack_cli estimate <archive>... */
#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#include "bsa_classic.h"
#include "mesh_pack.h"
#include "mod_file_generation.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef TEST_MESH_ESTIMATE_IO
static const char *inject_estimate;
ssize_t __real_pread(int, void *, size_t, off_t);
ssize_t __wrap_pread(int fd, void *buffer, size_t length, off_t offset) {
    if (length == 4 && inject_estimate) {
        int fail = !strcmp(inject_estimate, "error");
        inject_estimate = NULL;
        if (fail) { errno = EIO; return -1; }
        if (fchmod(fd, 0400)) abort();
    }
    return __real_pread(fd, buffer, length, offset);
}
#endif

static size_t stop_after;
static int progress(void *ctx, size_t done, size_t total, const char *path) {
    (void)ctx; (void)total; (void)path;
    return stop_after && done >= stop_after;
}

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "estimate-confirm")) {
        size_t count = (size_t)argc - 2;
        const char *const *paths = (const char *const *)(argv + 2);
        SkyrimFileGeneration *stamps = calloc(count, sizeof *stamps);
        if (!stamps) return 2;
#ifdef TEST_MESH_ESTIMATE_IO
        inject_estimate = getenv("MESH_TEST_DURING_ESTIMATE");
#endif
        uint64_t bytes;
        int error = skyrim_meshpack_estimate_checked(paths, count, stamps, &bytes);
        printf("error=%d estimate=%llu\n", error, (unsigned long long)bytes);
        fflush(stdout);
        if (!error && getchar() != EOF)
            printf("match=%d\n", skyrim_meshpack_sources_match(paths, count, stamps));
        free(stamps);
        return 0;
    }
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
