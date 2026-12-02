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
enum SkyrimEceCommitEvent {
    SkyrimEceCommitReset, SkyrimEceCommitTick, SkyrimEceCommitDispatch, SkyrimEceCommitCurrent,
    SkyrimEceCommitUI, SkyrimEceCommitMark, SkyrimEceCommitActor, SkyrimEceCommitEnd, SkyrimEceCommitFailed
};
typedef bool (*PcGuestEceCommitFn)(struct CPU *, enum SkyrimEceCommitEvent, uint32_t, SkyrimEceCommit *);
extern bool skyrim_ece_nose_commit_selected;
bool skyrim_ece_nose_commit_notify(struct CPU *, enum SkyrimEceCommitEvent, uint32_t, SkyrimEceCommit *);
#ifdef __cplusplus
}
#endif
