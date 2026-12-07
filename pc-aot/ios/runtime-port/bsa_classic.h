/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
/* Read-only reader for classic Skyrim (BSA version 104) archives. Portable C; the archive is only ever
 * opened for reading. Names are returned lower-case with '/' separators ("meshes/architecture/x.nif"). */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SkyrimBsa SkyrimBsa;

/* 0 on success, negative on error (not a version-104 BSA, truncated tables, out of memory). */
int skyrim_bsa_open(const char *path, SkyrimBsa **out);
/* Direct regular child of directory, no links. Bound tables, records and
 * expanded paths before allocating any archive metadata. */
int skyrim_bsa_open_at_limited(int directory, const char *name, size_t metadata_limit, SkyrimBsa **out);
void skyrim_bsa_close(SkyrimBsa *a);
size_t skyrim_bsa_count(const SkyrimBsa *a);
const char *skyrim_bsa_name(const SkyrimBsa *a, size_t i);
/* Size of the file once unpacked (reads 4 bytes for a compressed file); 0 on error. */
uint64_t skyrim_bsa_unpacked_size(const SkyrimBsa *a, size_t i);
/* Distinguishes a zero-length member from unreadable size metadata. */
int skyrim_bsa_unpacked_size_checked(const SkyrimBsa *a, size_t i, uint64_t *size);
/* Reads and, if needed, inflates file i into a malloc'ed buffer (free it). Returns 0 or a negative error. */
int skyrim_bsa_read(const SkyrimBsa *a, size_t i, uint8_t **out, size_t *size);

/* Same contract, with a byte limit on both the stored and inflated buffers. */
int skyrim_bsa_read_limited(const SkyrimBsa *a, size_t i, size_t limit, uint8_t **out, size_t *size);

/* Read-only evidence for a Classic archive stream. Both FDs must already be
 * held: the profile-selected archive and the file backing this exact stream.
 * offset is its physical member start, size its expanded length after Open.
 * Only unambiguous named entries without embedded filenames are supported.
 * Reading uses pread and leaves the guest's file position untouched. */
bool skyrim_bsa_matches_open_member(int profile_fd, int stream_fd, const char *canonical_member,
                                    uint32_t offset, uint32_t size, bool compressed,
                                    size_t metadata_limit, size_t payload_limit,
                                    const uint8_t expected_sha256[32],
                                    bool (*sha256)(const void *, size_t, uint8_t[32]));

#ifdef __cplusplus
}
#endif
