/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
/* Builds an optimised copy of the game's meshes from its classic BSA archives. Portable C (POSIX threads).
 *
 * Reads the archives (never writes them), optimises every .nif / .bto with mesh_opt_core, checks the
 * result with the independent mesh_opt_verify, and writes only the files that changed and passed, as loose
 * files under `out_dir`. A file that did not improve, that could not be read or that failed the check is
 * simply not written (the game then keeps using the original) and is counted.
 * An output or progress write error stops the job and keeps the workspace for retry.
 *
 * Archives are given in the order the game applies them: a later archive wins for the same path. */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *const *archives;       /* existing classic BSA paths, lowest priority first */
    size_t narchives;
    const char *out_dir;               /* staging folder; files are written as out_dir/<lower-case path> */
    const char *state_path;            /* progress file for resuming (appended to); may be NULL */
    unsigned nif_targets;              /* SKYRIM_MESHOPT_* flags for .nif files */
    unsigned bto_targets;              /* ... for object-LOD .bto files (usually SKYRIM_MESHOPT_SHAPES) */
    unsigned threads;                  /* worker threads (1 to 4) */
    /* Called after every file, from any worker (serialised). Return non-zero to stop. */
    int (*progress)(void *ctx, size_t done, size_t total, const char *path);
    void *ctx;
} SkyrimMeshPack;

typedef struct {
    size_t files;                      /* candidates (.nif / .bto after resolving archive priority) */
    size_t done;                       /* processed in this run or recorded as done by an earlier one */
    size_t written;                    /* changed, verified and written */
    size_t unchanged;                  /* nothing to improve (or no improvement) */
    size_t rejected;                   /* the independent check failed: the original is kept */
    size_t unreadable;                 /* not a Skyrim LE NIF, or a read/write error: the original is kept */
    size_t resumed;                    /* skipped because an earlier run had finished them */
    int cancelled;                     /* the progress callback asked to stop */
    uint64_t bytes_written;
    double triangles, acmr_before, acmr_after;
} SkyrimMeshPackResult;

/* Bytes the optimised files will need at most (sum of the unpacked sizes of the candidates). 0 on error. */
uint64_t skyrim_meshpack_estimate(const char *const *archives, size_t narchives);
struct SkyrimFileGeneration;
/* Estimate once on a worker. The caller supplies one stamp per archive and
 * keeps it only until confirmation. A changed input yields EAGAIN. */
int skyrim_meshpack_estimate_checked(const char *const *archives, size_t count,
                                     struct SkyrimFileGeneration *generations, uint64_t *bytes);
int skyrim_meshpack_sources_match(const char *const *archives, size_t count, const struct SkyrimFileGeneration *generations);

/* 0 when every candidate was handled (even if some were kept as they were), negative on a setup error
 * (an archive cannot be read, out_dir cannot be created, a write failed). A stop requested by the
 * progress callback returns 0 with cancelled set, provided no error occurred. */
enum { SKYRIM_MESHPACK_WRITE_FAILED = -5 };
int skyrim_meshpack_run(const SkyrimMeshPack *job, SkyrimMeshPackResult *result);

/* Read-only recovery for a completed package: compare every loose NIF/BTO with its winning
 * source, using the build targets and the current .tri protection. Verifies the package
 * manifest counts and reproduces optimizer bytes in memory without writing to the package. 1 compatible, 0 incompatible,
 * -1 when checking was not possible (I/O, memory, cancellation or resource limit). */
int skyrim_meshpack_verify_existing(const SkyrimMeshPack *job, uint64_t expected_files, uint64_t expected_bytes);

#ifdef __cplusplus
}
#endif
