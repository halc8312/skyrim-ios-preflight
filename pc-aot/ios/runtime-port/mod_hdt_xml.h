/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "mesh_opt_core.h"
#include <stdbool.h>
#include <stddef.h>

enum { SKYRIM_HDT_XML_LIMIT = 1024 * 1024 };
typedef enum { HDT_XML_INVALID, HDT_XML_UNRECOGNIZED, HDT_XML_SYSTEM } SkyrimHdtXmlStatus;
enum { HDT_BODY_LIMIT = 64, HDT_PAIR_LIMIT = 128, HDT_BONE_NAME = 96 };
typedef struct {
    unsigned bodies, constraints;
    bool bindings_known;
    char names[HDT_BODY_LIMIT][HDT_BONE_NAME];
    unsigned endpoints[HDT_PAIR_LIMIT][2];
} SkyrimHdtSystem;
#define HDT_SKELETON_LIMIT (8u * 1024u * 1024u)
const char *skyrim_hdt_skeleton_path(bool female);
int skyrim_hdt_loose_skeleton_read(const char *const *roots, size_t count, bool female,
                                   size_t *provider, unsigned char **bytes, size_t *size);

/* Report the two reference arrays of an HDT PE 14.28 default physics system.
 * No scene, simulation or external XML resource is opened. */
SkyrimHdtXmlStatus skyrim_hdt_xml_system(const unsigned char *data, size_t size, SkyrimHdtSystem *out);

/* Read the per-body motion state's local center for the same bound XML
 * system. On unsupported fields, known is false and no partial centers
 * are returned. Values follow the system's rigidBodies array. The default
 * template must also match the reviewed transform and sweep vectors. */
typedef struct {
    bool known, default_template;
    float local[HDT_BODY_LIMIT][3];
} SkyrimHdtMassCenters;
SkyrimHdtXmlStatus skyrim_hdt_xml_mass_centers(const unsigned char *data, size_t size,
                                               SkyrimHdtSystem *out, SkyrimHdtMassCenters *centers);

typedef struct {
    float origin[3], center[3];
} SkyrimHdtBodyStart;

/* Project the XML mass center into Havok units using the already matched
 * bone's world frame. This does not acquire a scene transform or insert
 * entities. On failure, out remains untouched. */
bool skyrim_hdt_place_mass_center(const SkyrimSkeletonPose *bone, const float local_center[3],
                                   SkyrimHdtBodyStart *out);

/* Returns 1 with caller-owned bytes, 0 if absent, -1 if the selected file
 * cannot be read. A known provider is returned even for a failed read. */
int skyrim_hdt_default_xml_read(const char *const *roots, size_t count, size_t *provider,
                                unsigned char **bytes, size_t *size);

typedef enum { HDT_SOURCE_UNKNOWN, HDT_SOURCE_LOOSE, HDT_SOURCE_VANILLA_BSA } SkyrimHdtSource;
enum { HDT_DEFAULT_BODY_COUNT = 8 };
typedef struct {
    SkyrimHdtSource source;
    size_t provider;
    bool inspected;
    unsigned hits[HDT_BODY_LIMIT], matched_bodies, matched_pairs;
    bool starts_known;
    SkyrimHdtBodyStart starts[HDT_DEFAULT_BODY_COUNT];
} SkyrimHdtSkeleton;

/* Index 0 is the default male path and index 1 the default female path. If no
 * loose file wins, inspect the original mesh archive as a named reference. */
void skyrim_hdt_inspect_skeletons(const SkyrimHdtSystem *system, const char *const *roots,
                                  size_t count, bool first_is_original, const SkyrimHdtMassCenters *centers,
                                  SkyrimHdtSkeleton result[2]);

/* Emit only the outcome of the requested file inspection. No game-world state,
 * bone names, coordinates, paths or profile identifiers are included. */
void skyrim_hdt_log_inspection(int found, SkyrimHdtXmlStatus status, const SkyrimHdtSystem *system,
                               const SkyrimHdtSkeleton result[2]);
