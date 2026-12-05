/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "mod_ece_slot.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One in-memory preset request. No file paths, guest callbacks or
 * UIKit objects. The app must opt in for the current deployed profile. */
typedef struct {
    uint8_t profile[16]; /* NSUUID bytes, all zero when disabled */
    uint64_t profile_generation, menu_generation;
} SkyrimEceScope;

typedef enum { SKYRIM_ECE_IMPORTED = 1, SKYRIM_ECE_BUNDLED, SKYRIM_ECE_VERTEX_DRAFT } SkyrimEcePresetKind;
typedef struct {
    SkyrimEcePresetKind kind;
    unsigned index; /* Imported 1..40, bundled 0..9 */
    uint8_t digest[32]; /* SHA-256 of the exact validated slot bytes */
    float nose_height; /* Legacy mode when face.present is zero */
    SkyrimEceStockFace face;
    bool preview_vertices; /* Explicit temporary preview of the hashed source. */
    bool save_vertices; /* Also transfer the verified offsets to ECE's save quest. */
    uint32_t draft_fields; /* Explicit editor changes to fields present in the hashed source. */
} SkyrimEceChoice;

typedef enum { SKYRIM_ECE_LIVE_MENU = 1, SKYRIM_ECE_NEXT_OPEN } SkyrimEceWhen;
typedef enum {
    SKYRIM_ECE_IDLE, SKYRIM_ECE_SELECTED, SKYRIM_ECE_CONFIRMED, SKYRIM_ECE_CLAIMED,
    SKYRIM_ECE_DISPATCHED, SKYRIM_ECE_GEOMETRY_VERIFIED,
    SKYRIM_ECE_APPLIED, SKYRIM_ECE_UNCHANGED, SKYRIM_ECE_REFUSED, SKYRIM_ECE_CANCELLED,
    SKYRIM_ECE_EXPIRED, SKYRIM_ECE_COLLISION, SKYRIM_ECE_DROPPED,
    SKYRIM_ECE_UNCONFIRMED, SKYRIM_ECE_CLEANUP_FAILED, SKYRIM_ECE_VERTEX_PREVIEWED,
    SKYRIM_ECE_VERTEX_SAVING, SKYRIM_ECE_VERTEX_SAVED
} SkyrimEceStatus;

typedef struct {
    SkyrimEceScope scope;
    uint64_t serial;
    SkyrimEceChoice choice;
    SkyrimEceWhen when;
    SkyrimEceStatus status;
    uint32_t player_race;
    bool enabled, menu_open, quarantined, stock_face, vertex_preview, player_female;
} SkyrimEceView;

/* Host calls bind on launch, profile replacement and every load, even for
 * the same UUID. NULL disables. Quarantine lasts until app restart. */
bool skyrim_ece_request_bind(const uint8_t profile[16]);
SkyrimEceView skyrim_ece_request_snapshot(void);

/* Retain a choice for at most 120 s from selection. NEXT_OPEN only
 * preselects it in the first actual open after this closed scope.
 * Confirmation always requires a SELECTED view of the live instance.
 * Neither option survives load/recreation. Competing selections in the
 * same scope drop the pending request and neither is queued. */
bool skyrim_ece_request_select(const SkyrimEceView *seen, SkyrimEceWhen when,
                               const SkyrimEceChoice *choice, SkyrimEceView *selected);
bool skyrim_ece_request_confirm(const SkyrimEceView *selected);
/* Explicit Apply in the editor. Retain the exact bytes only for this live request.
 * The engine takes ownership once, after claiming on the menu thread. */
bool skyrim_ece_request_apply_vertex_draft(const SkyrimEceView *seen, const SkyrimEceChoice *choice,
                                          const void *bytes, size_t length);
bool skyrim_ece_request_cancel(uint64_t serial);

struct CPU;
typedef struct {
    SkyrimEceScope scope;
    const struct CPU *cpu;
    uint32_t menu, actor, base;
} SkyrimEceOwner;
uint8_t *skyrim_ece_request_take_vertex_draft(const SkyrimEceOwner *owner, uint64_t serial, size_t *length);

/* Trusted host only. Open once per instance, never every frame. Call
 * again on recreation, even at the same address. Close on destruction.
 * The opening thread alone can use this token. Compare against freshly
 * resolved CPU and identities before every operation. */
bool skyrim_ece_request_open(const SkyrimEceScope *scope, const struct CPU *cpu,
                             uint32_t menu, uint32_t actor, uint32_t base, bool stock_face,
                             SkyrimEceOwner *owner);
bool skyrim_ece_request_open_race(const SkyrimEceScope *, const struct CPU *, uint32_t menu,
                                  uint32_t actor, uint32_t base, bool stock_face,
                                  uint32_t player_race, bool female, SkyrimEceOwner *);
bool skyrim_ece_request_close(const SkyrimEceOwner *owner);
/* Trusted lifecycle boundary including teardown or race/sex change.
 * May run on another thread. Invalidates even a closed preselection
 * and preserves profile binding. Never grants authority to open. */
void skyrim_ece_request_reset_menu(void);
void skyrim_ece_request_vertex_available(const SkyrimEceOwner *, bool);
bool skyrim_ece_request_claim(const SkyrimEceOwner *owner, SkyrimEceView *claimed);
bool skyrim_ece_request_current(const SkyrimEceOwner *owner, uint64_t serial);

/* Dispatch once before calling the synchronous editor. Supply the
 * identity/hash/value revalidated from the bytes it will actually use.
 * Cancellation can win up to this boundary. The host must hold the
 * live menu/player scope through the operation and recheck it in the
 * editor. A successful dispatch is not proof of any stock effect. */
bool skyrim_ece_request_dispatch(const SkyrimEceOwner *owner, uint64_t serial,
                                 const SkyrimEceChoice *validated);

typedef enum {
    /* REFUSED and UNCHANGED certify that the setter never ran. */
    SKYRIM_ECE_REPORT_REFUSED, SKYRIM_ECE_REPORT_UNCHANGED,
    SKYRIM_ECE_REPORT_GEOMETRY, SKYRIM_ECE_REPORT_UI_REFRESH,
    SKYRIM_ECE_REPORT_MARK_ACCEPTED, SKYRIM_ECE_REPORT_ACTOR_REFRESH,
    SKYRIM_ECE_REPORT_UNCONFIRMED, SKYRIM_ECE_REPORT_CLEANUP_FAILED, SKYRIM_ECE_REPORT_VERTEX
} SkyrimEceReport;

/* Report verified events in order from this exact synchronous operation. */
bool skyrim_ece_request_report(const SkyrimEceOwner *owner, uint64_t serial, SkyrimEceReport event);
/* The scene and save quest callbacks can arrive on different game threads. */
bool skyrim_ece_request_vertex_readback(const SkyrimEceScope *scope, uint64_t serial, bool stored);

/* Only at actual operation end. After geometry, slider publication,
 * accepted face-change mark and actor refresh, call finalize once to
 * durably clear the pending marker. Serialized with reset/close. The
 * callback must do only marker cleanup and NEVER call back into the
 * coordinator, game or UI. Missing evidence or failed cleanup after
 * dispatch quarantines edits. APPLIED does not certify rendering or ESS. */
bool skyrim_ece_request_finish(const SkyrimEceOwner *owner, uint64_t serial,
                               bool (*finalize)(void *context), void *context);

#ifdef __cplusplus
}
#endif
