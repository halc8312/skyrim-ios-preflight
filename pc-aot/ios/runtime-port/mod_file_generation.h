/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/* Operation-local identity. Ignore access time, which reading can change. */
typedef struct SkyrimFileGeneration { uint64_t words[9]; } SkyrimFileGeneration;

static inline SkyrimFileGeneration skyrim_file_generation(const struct stat *st) {
#ifdef __APPLE__
    const struct timespec m = st->st_mtimespec, c = st->st_ctimespec;
#else
    const struct timespec m = st->st_mtim, c = st->st_ctim;
#endif
    return (SkyrimFileGeneration){{st->st_dev, st->st_ino, st->st_size, st->st_mode, st->st_nlink,
                                  m.tv_sec, m.tv_nsec, c.tv_sec, c.tv_nsec}};
}

static inline int skyrim_file_generation_matches(const SkyrimFileGeneration *expected, const struct stat *st) {
    SkyrimFileGeneration actual = skyrim_file_generation(st);
    return memcmp(expected->words, actual.words, sizeof actual.words) == 0;
}
