/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct CPU;
typedef struct {
    uint64_t ticket;
    uint32_t actor, base, movie, table, count, index, bits;
} SkyrimEceCommit;

/* Prefix remains the original commit. The extended descriptor is writable
 * only for TickFace. All later events use just the original prefix. */
enum { SKYRIM_ECE_COMMIT_FIELDS = 18 };
typedef struct {
    uint32_t field, index, bits;
} SkyrimEceCommitField;
typedef struct {
    SkyrimEceCommit anchor;
    uint32_t fields;
    SkyrimEceCommitField edit[SKYRIM_ECE_COMMIT_FIELDS];
} SkyrimEceFaceCommit;

/* Synchronous private ABI for one stock part visit. The host retains the
 * authenticated objects and checks the resulting coordinates independently. */
typedef struct {
    uint32_t actor, face, part, geometry, model_data, tri, record, name;
} SkyrimEceVertexTarget;
typedef bool (*PcGuestVertexApply)(struct CPU *, const SkyrimEceVertexTarget *, float,
                                   const int16_t *, unsigned, bool *consumed);
typedef struct {
    SkyrimEceCommit anchor;
    PcGuestVertexApply apply;
} SkyrimEceVertexCommit;

typedef struct {
    SkyrimEceCommit anchor;
    uint32_t shape, extra, positions, model;
} SkyrimEceFodEvent;

typedef struct {
    SkyrimEceCommit anchor;
    float xyz[3], scale;
} SkyrimEceLocalTransform;

enum SkyrimEceCommitEvent {
    SkyrimEceCommitTaskQueue = 32,
    SkyrimEceBodyBegin, SkyrimEceBodyLocal, SkyrimEceBodyEnd,
    SkyrimEceCommitReset = 0, SkyrimEceCommitTick, SkyrimEceCommitDispatch, SkyrimEceCommitCurrent,
    SkyrimEceCommitUI, SkyrimEceCommitMark, SkyrimEceCommitActor, SkyrimEceCommitEnd, SkyrimEceCommitFailed,
    /* Query the newer host with a NULL commit. An older host returns false.
     * TickFace takes &SkyrimEceFaceCommit.anchor or NULL when not idle. */
    SkyrimEceCommitSupportsFace, SkyrimEceCommitTickFace,
    SkyrimEceCommitSupportsVertex, SkyrimEceCommitTickVertex, SkyrimEceCommitVertexRequested, SkyrimEceCommitVertex,
    SkyrimEceFodBuilt, SkyrimEceFodRetiring, SkyrimEcePlayerScene,
    SkyrimEceCommitQuestRestore = 64
};
typedef bool (*PcGuestEceCommitFn)(struct CPU *, enum SkyrimEceCommitEvent, uint32_t, SkyrimEceCommit *);
extern bool skyrim_ece_nose_commit_selected;
bool skyrim_ece_nose_commit_notify(struct CPU *, enum SkyrimEceCommitEvent, uint32_t, SkyrimEceCommit *);
#ifdef __cplusplus
}
#endif
