/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SKYRIM_ECE_PROFILE_MATCH,
    SKYRIM_ECE_PROFILE_MISSING,
    SKYRIM_ECE_PROFILE_NONDEFAULT,
    SKYRIM_ECE_PROFILE_UNREADABLE
} SkyrimEceProfileStatus;

/* Compute SHA-256 of exactly length bytes of the borrowed fd, then check EOF.
 * The fd is read-only, regular, and positioned at byte zero. */
typedef bool (*SkyrimEceProfileDigest)(int fd, size_t length, uint8_t result[32]);

/* Check the loose winners in the already-deployed Data directory belonging to
 * the selected profile. The caller holds that view stable for the call. MATCH
 * identifies the reviewed default ECE 1.59 assets for the female Nord case.
 * The guest receiver and its selected FaceGen resource must be verified
 * independently before any application. */
SkyrimEceProfileStatus skyrim_ece_profile_check_female_nord(int data_fd, SkyrimEceProfileDigest digest);

/* On MATCH, returns the same open file that passed the winning loose TRI digest check. */
SkyrimEceProfileStatus skyrim_ece_profile_open_female_nord(int data_fd, SkyrimEceProfileDigest digest,
                                                            int *face_fd, struct stat *identity);

typedef enum {
    SKYRIM_ECE_PART_UNKNOWN,
    SKYRIM_ECE_PART_HEAD,
    SKYRIM_ECE_PART_EYES,
    SKYRIM_ECE_PART_MOUTH,
    SKYRIM_ECE_PART_BROWS,
    SKYRIM_ECE_PART_MASK_LEFT,
    SKYRIM_ECE_PART_MASK_RIGHT,
#define ECE_EXTRA_PART(key, ...) SKYRIM_ECE_PART_##key,
#include "ece_part_identities.h"
#undef ECE_EXTRA_PART
    SKYRIM_ECE_PART_COUNT
} SkyrimEcePart;
enum { SKYRIM_ECE_PART_PATH_LIMIT = 128, SKYRIM_ECE_MORPH_UNKNOWN = -2, SKYRIM_ECE_MORPH_ABSENT = -1 };

typedef struct {
    uint16_t vertices, records;
    int16_t nose_up, nose_down; /* Zero-based ordinary TRI record indices. */
} SkyrimEcePartInfo;

/* Applicable only to a head already verified by either open routine. */
extern const SkyrimEcePartInfo skyrim_ece_profile_head_info;

/* Exact request bytes, excluding the NUL. Relative paths start at actors/,
 * Data-relative paths at meshes/. Only ASCII case and slash direction vary.
 * A recognized path alone says nothing about the file or active guest. */
SkyrimEcePart skyrim_ece_profile_part(const char *path, size_t length, bool relative);

/* Check just this loose CharGen TRI in the stable deployed view. MATCH
 * returns the verified fd at offset zero (caller closes it), its identity,
 * and metadata verified against the complete 1.59 table. ABSENT means the
 * digest-pinned file contains no such morph. Failure returns fd = -1, zero
 * identity/counts and UNKNOWN indices. Guest selection/parse proof remains
 * separate, as does the existing female Nord profile compatibility check. */
SkyrimEceProfileStatus skyrim_ece_profile_open_part(int data_fd, SkyrimEceProfileDigest digest,
                                                   SkyrimEcePart part, int *fd, struct stat *identity,
                                                   SkyrimEcePartInfo *info);

typedef struct {
    uint8_t *ini, *tri;
    size_t ini_size, tri_size;
} SkyrimEcePreviewAssets;

typedef enum {
    SKYRIM_ECE_REFERENCE_UNKNOWN, SKYRIM_ECE_REFERENCE_HUMAN,
    SKYRIM_ECE_REFERENCE_ELF, SKYRIM_ECE_REFERENCE_ORC
} SkyrimEceReferenceGroup;
typedef struct {
    SkyrimEceReferenceGroup group;
    unsigned vertices; /* ECE 1.59 reference topology, not an active actor ID. */
    bool stock_nord_female;
    uint32_t stock_head; /* Preset head identity. An ff prefix denotes the optional ygNord ESP. */
} SkyrimEceReference;

/* Resolve ECE's race comment, sex slider and vertex count along with optional
 * save-origin metadata. Unknown or conflicting explicit evidence has no model. */
SkyrimEceReference skyrim_ece_reference(const char *slot, size_t size, unsigned vertex_count);
SkyrimEceProfileStatus skyrim_ece_profile_reference_assets(int data_fd, SkyrimEceReference reference,
    bool (*digest)(const void *, size_t, uint8_t[32]), SkyrimEcePreviewAssets *out);
SkyrimEcePartInfo skyrim_ece_reference_head_info(SkyrimEceReference reference);
bool skyrim_ece_profile_slider_matches(int data_fd, SkyrimEceReferenceGroup group,
    bool (*digest)(const void *, size_t, uint8_t[32]));
bool skyrim_ece_profile_ygnord(int data_fd, bool (*digest)(const void *, size_t, uint8_t[32]));
/* Caller owns the pinned bytes on success. */
bool skyrim_ece_profile_vertex_table(int data_fd,bool (*digest)(const void *,size_t,uint8_t[32]),uint8_t **out,size_t *length);
bool skyrim_ece_profile_vertex_table_matches(int data_fd, bool (*digest)(const void *, size_t, uint8_t[32]));
/* Race-specific INI, head CharGen and the five assigned head extensions, in that order. */
enum { SKYRIM_ECE_NAMED_ASSETS=7 };
typedef struct { uint8_t *data[SKYRIM_ECE_NAMED_ASSETS]; size_t size[SKYRIM_ECE_NAMED_ASSETS]; } SkyrimEceNamedAssets;
bool skyrim_ece_profile_part_assets(int data,unsigned group,bool female,SkyrimEcePart part,
                                    bool (*digest)(const void *,size_t,uint8_t[32]),
                                    SkyrimEceNamedAssets *out,unsigned *sources,unsigned *vertices);

/* Verify race assignment and optional overrides before using the standard
 * skeleton expressions for a particular configured race group. */
enum { SKYRIM_ECE_BODY_BEAST=4, SKYRIM_ECE_BODY_GROUPS=5 };
unsigned skyrim_ece_profile_slider_options(int data,bool (*digest)(const void *,size_t,uint8_t[32]),unsigned *step_factor);
unsigned skyrim_ece_profile_body_scale(int data,bool (*digest)(const void *,size_t,uint8_t[32]));
bool skyrim_ece_profile_beast_body(int data,bool (*digest)(const void *,size_t,uint8_t[32]),uint8_t **out,size_t *size);
int skyrim_ece_profile_text_fd(int data,const char *language);
bool skyrim_ece_profile_more_body(int data,SkyrimEceReferenceGroup group, bool (*digest)(const void *,size_t,uint8_t[32]),uint8_t **out,size_t *length);
bool skyrim_ece_profile_body_assignment(int data_fd, bool (*digest)(const void *, size_t, uint8_t[32]));

/* Read the two files used by the standard female Nord model. The hash is
 * calculated on the same private bytes the preview will consume. Free both
 * buffers after a match. All fields are zero on failure. */
SkyrimEceProfileStatus skyrim_ece_profile_preview_assets(int data_fd,
    bool (*digest)(const void *, size_t, uint8_t[32]), SkyrimEcePreviewAssets *out);

#ifdef __cplusplus
}
#endif
