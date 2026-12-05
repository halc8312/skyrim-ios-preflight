/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_request.h"
#include "mod_ece_race.h"
#include "mod_deploy.h"

#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* No receiver dereference, guest or UI calls under this lock. The only
 * I/O is terminal marker cleanup. The opening thread needs its private generation:
 * recycling a pthread or a CPU address cannot transfer ownership. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local uint64_t opened;
static SkyrimEceView view;
static SkyrimEceOwner owner;
enum { READY_TO_FINISH = -1 };
static int expected;
static uint64_t serial, started;
static uint8_t *vertex_draft;
static size_t vertex_draft_length;

static void discard_draft(void) {
    free(vertex_draft);
    vertex_draft = NULL;
    vertex_draft_length = 0;
}

static bool nonzero(const uint8_t *bytes, size_t n) {
    for (size_t i = 0; i < n; ++i) if (bytes[i]) return true;
    return false;
}

static bool same_scope(const SkyrimEceScope *s) {
    return s && s->profile_generation == view.scope.profile_generation &&
           s->menu_generation == view.scope.menu_generation &&
           !memcmp(s->profile, view.scope.profile, sizeof s->profile);
}

static bool valid_choice(const SkyrimEceChoice *c) {
    if (!c || !nonzero(c->digest, sizeof c->digest) ||
        !((c->kind == SKYRIM_ECE_IMPORTED && c->index >= 1 && c->index <= 40) ||
          (c->kind == SKYRIM_ECE_BUNDLED && c->index < SKYRIM_ECE_BUNDLED_COUNT) ||
          (c->kind == SKYRIM_ECE_VERTEX_DRAFT && !c->index && c->save_vertices))) return false;
    if (c->save_vertices && !c->preview_vertices) return false;
    if (c->preview_vertices && (!view.vertex_preview || !c->face.present || c->draft_fields)) return false;
    if (c->draft_fields & ~c->face.present) return false;
    if (!c->face.present) return isfinite(c->nose_height) && c->nose_height >= -1 && c->nose_height <= 1;
    if (!view.stock_face || c->face.present >> SKYRIM_ECE_STOCK_FIELDS) return false;
    for (unsigned i = 0; i < SKYRIM_ECE_STOCK_FIELDS; ++i)
        if ((c->face.present & (1u << i)) && !(c->face.value[i] >= -1 && c->face.value[i] <= 1))
            return false;
    return true;
}

static bool same_choice(const SkyrimEceChoice *c) {
    return c && c->kind == view.choice.kind && c->index == view.choice.index &&
           !memcmp(c->digest, view.choice.digest, sizeof c->digest) &&
           c->preview_vertices == view.choice.preview_vertices && c->save_vertices == view.choice.save_vertices &&
           c->draft_fields == view.choice.draft_fields && c->face.present == view.choice.face.present &&
           (c->face.present ? c->face.other_rows == view.choice.face.other_rows &&
                             !memcmp(c->face.value, view.choice.face.value, sizeof c->face.value)
                            : !memcmp(&c->nose_height, &view.choice.nose_height, sizeof c->nose_height));
}

static bool pending(void) {
    return view.status >= SKYRIM_ECE_SELECTED && view.status <= SKYRIM_ECE_GEOMETRY_VERIFIED;
}

static bool dispatched(void) {
    return view.status == SKYRIM_ECE_DISPATCHED || view.status == SKYRIM_ECE_GEOMETRY_VERIFIED;
}

static void quarantine(SkyrimEceStatus status) {
    discard_draft();
    view.quarantined = true;
    view.status = status;
}

static void invalidate(SkyrimEceStatus reason) {
    discard_draft();
    if (dispatched()) quarantine(SKYRIM_ECE_UNCONFIRMED);
    else if (pending()) view.status = reason;
}

static bool monotonic(uint64_t *out) {
    const uint64_t billion = UINT64_C(1000000000);
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) || ts.tv_sec < 0 || ts.tv_nsec < 0 ||
        (uint64_t)ts.tv_nsec >= billion || (uint64_t)ts.tv_sec >= UINT64_MAX / billion) return false;
    *out = (uint64_t)ts.tv_sec * billion + (uint64_t)ts.tv_nsec;
    return true;
}

static void enter(void) {
    pthread_mutex_lock(&lock);
    uint64_t now;
    if (pending() && (!monotonic(&now) || now < started || now - started >= UINT64_C(120000000000)))
        invalidate(SKYRIM_ECE_EXPIRED);
}

static bool leave(bool result) {
    pthread_mutex_unlock(&lock);
    return result;
}

/* Every open/close/recreation changes generation. Retire old identities
 * and UI evidence before publishing any new scope. Never wrap a token. */
static bool advance(bool preselected) {
    if (!preselected) {
        const bool had_request = pending();
        invalidate(SKYRIM_ECE_DROPPED);
        if (!had_request && !view.quarantined) view.status = SKYRIM_ECE_IDLE;
        view.serial = 0;
        view.when = 0;
        view.choice = (SkyrimEceChoice){0};
    }
    view.menu_open = false;
    view.stock_face = false;
    view.player_race = 0;
    view.player_female = false;
    view.vertex_preview = false;
    owner = (SkyrimEceOwner){0};
    if (view.scope.menu_generation == UINT64_MAX) {
        quarantine(SKYRIM_ECE_UNCONFIRMED);
        return false;
    }
    ++view.scope.menu_generation;
    return true;
}

bool skyrim_ece_request_bind(const uint8_t profile[16]) {
    enter();
    view.enabled = false;
    memset(view.scope.profile, 0, sizeof view.scope.profile);
    if (!advance(false) || view.scope.profile_generation == UINT64_MAX) {
        quarantine(SKYRIM_ECE_UNCONFIRMED);
        return leave(false);
    }
    ++view.scope.profile_generation;
    if (profile && nonzero(profile, sizeof view.scope.profile)) {
        memcpy(view.scope.profile, profile, sizeof view.scope.profile);
        view.enabled = true;
    }
    return leave(!view.quarantined && (!profile || view.enabled));
}

SkyrimEceView skyrim_ece_request_snapshot(void) {
    enter();
    SkyrimEceView copy = view;
    leave(true);
    return copy;
}

static bool select_locked(const SkyrimEceView *seen, SkyrimEceWhen when,
                          const SkyrimEceChoice *choice, SkyrimEceView *selected) {
    if (view.status==SKYRIM_ECE_VERTEX_SAVING || !seen || !selected || !valid_choice(choice) || !view.enabled || view.quarantined ||
        !same_scope(&seen->scope) || seen->menu_open != view.menu_open ||
        when != (view.menu_open ? SKYRIM_ECE_LIVE_MENU : SKYRIM_ECE_NEXT_OPEN)) return false;
    if (pending()) {
        invalidate(SKYRIM_ECE_COLLISION);
        return false;
    }
    if (seen->serial != view.serial || seen->status != view.status ||
        serial == UINT64_MAX || !monotonic(&started)) return false;
    discard_draft();
    view.serial = ++serial;
    view.choice = *choice;
    view.when = when;
    view.status = SKYRIM_ECE_SELECTED;
    *selected = view;
    return true;
}

bool skyrim_ece_request_select(const SkyrimEceView *seen, SkyrimEceWhen when,
                               const SkyrimEceChoice *choice, SkyrimEceView *selected) {
    enter();
    return leave(choice && choice->kind != SKYRIM_ECE_VERTEX_DRAFT && select_locked(seen,when,choice,selected));
}

bool skyrim_ece_request_apply_vertex_draft(const SkyrimEceView *seen, const SkyrimEceChoice *choice,
                                          const void *bytes, size_t length) {
    if (!choice || choice->kind != SKYRIM_ECE_VERTEX_DRAFT || !bytes || !length || length > SKYRIM_ECE_SLOT_LIMIT)
        return false;
    uint8_t *copy = malloc(length);
    if (!copy) return false;
    memcpy(copy,bytes,length);
    SkyrimEceView selected;
    enter();
    if (!select_locked(seen,SKYRIM_ECE_LIVE_MENU,choice,&selected)) {
        free(copy);
        return leave(false);
    }
    vertex_draft = copy;
    vertex_draft_length = length;
    view.status = SKYRIM_ECE_CONFIRMED;
    return leave(true);
}

bool skyrim_ece_request_confirm(const SkyrimEceView *selected) {
    enter();
    if (!selected || view.status != SKYRIM_ECE_SELECTED || selected->status != view.status ||
        selected->serial != view.serial || !same_scope(&selected->scope) ||
        !view.menu_open || !selected->menu_open || selected->when != SKYRIM_ECE_LIVE_MENU ||
        !same_choice(&selected->choice)) return leave(false);
    view.status = SKYRIM_ECE_CONFIRMED;
    return leave(true);
}

bool skyrim_ece_request_cancel(uint64_t id) {
    enter();
    if (!id || view.serial != id || !pending() || dispatched()) return leave(false);
    view.status = SKYRIM_ECE_CANCELLED;
    discard_draft();
    return leave(true);
}

static bool receiver(uint32_t p) {
    return p >= 0x10000 && p < 0xE0000000u && !(p & 3);
}

bool skyrim_ece_request_open(const SkyrimEceScope *s, const struct CPU *cpu,
                             uint32_t menu, uint32_t actor, uint32_t base, bool stock_face,
                             SkyrimEceOwner *out) {
    return skyrim_ece_request_open_race(s, cpu, menu, actor, base, stock_face, 0x13746, true, out);
}

bool skyrim_ece_request_open_race(const SkyrimEceScope *s, const struct CPU *cpu,
                                  uint32_t menu, uint32_t actor, uint32_t base, bool stock_face,
                                  uint32_t player_race, bool female, SkyrimEceOwner *out) {
    enter();
    if (!view.enabled || !same_scope(s)) return leave(false);
    bool valid = out && cpu && skyrim_ece_race_head(player_race,female) && receiver(menu) && receiver(actor) && receiver(base) &&
                 menu != actor && menu != base && actor != base;
    bool carry = valid && !view.menu_open && view.status == SKYRIM_ECE_SELECTED &&
                 view.when == SKYRIM_ECE_NEXT_OPEN;
    if (!advance(carry) || !valid || view.quarantined) return leave(false);
    if (carry) view.when = SKYRIM_ECE_LIVE_MENU;
    view.menu_open = true;
    view.stock_face = stock_face;
    view.player_race = player_race;
    view.player_female = female;
    opened = view.scope.menu_generation;
    owner = (SkyrimEceOwner){view.scope, cpu, menu, actor, base};
    *out = owner;
    return leave(true);
}

/* Stale scopes and foreign threads have no authority. A different
 * receiver on the actual owning thread invalidates its entire instance. */
static bool owns(const SkyrimEceOwner *o) {
    if (!o || !view.menu_open || opened != view.scope.menu_generation || !same_scope(&o->scope)) return false;
    if (o->cpu != owner.cpu || o->menu != owner.menu || o->actor != owner.actor || o->base != owner.base) {
        advance(false);
        return false;
    }
    return true;
}

bool skyrim_ece_request_close(const SkyrimEceOwner *o) {
    enter();
    return leave(owns(o) && advance(false));
}

void skyrim_ece_request_reset_menu(void) {
    enter();
    advance(false);
    leave(true);
}

void skyrim_ece_request_vertex_available(const SkyrimEceOwner *o, bool available) {
    enter();
    if (owns(o)) view.vertex_preview = available;
    leave(true);
}

bool skyrim_ece_request_claim(const SkyrimEceOwner *o, SkyrimEceView *out) {
    enter();
    if (!out || !owns(o) || view.status != SKYRIM_ECE_CONFIRMED) return leave(false);
    view.status = SKYRIM_ECE_CLAIMED;
    *out = view;
    return leave(true);
}

uint8_t *skyrim_ece_request_take_vertex_draft(const SkyrimEceOwner *o, uint64_t id, size_t *length) {
    enter();
    uint8_t *result = NULL;
    if (length) {
        *length = 0;
        if (id && view.serial == id && view.status == SKYRIM_ECE_CLAIMED &&
            view.choice.kind == SKYRIM_ECE_VERTEX_DRAFT && owns(o)) {
            result = vertex_draft;
            *length = vertex_draft_length;
            vertex_draft = NULL;
            vertex_draft_length = 0;
        }
    }
    pthread_mutex_unlock(&lock);
    return result;
}

static bool current(const SkyrimEceOwner *o, uint64_t id) {
    return id && view.serial == id && (view.status == SKYRIM_ECE_CLAIMED || dispatched()) && owns(o);
}

bool skyrim_ece_request_current(const SkyrimEceOwner *o, uint64_t id) {
    enter();
    return leave(current(o, id));
}

bool skyrim_ece_request_dispatch(const SkyrimEceOwner *o, uint64_t id, const SkyrimEceChoice *validated) {
    enter();
    if (!current(o, id) || view.status != SKYRIM_ECE_CLAIMED) return leave(false);
    if (!same_choice(validated)) {
        view.status = SKYRIM_ECE_REFUSED;
        return leave(false);
    }
    view.status = SKYRIM_ECE_DISPATCHED;
    expected = SKYRIM_ECE_REPORT_GEOMETRY;
    return leave(true);
}

bool skyrim_ece_request_report(const SkyrimEceOwner *o, uint64_t id, SkyrimEceReport event) {
    enter();
    if (!current(o, id)) return leave(false);
    if (event == SKYRIM_ECE_REPORT_VERTEX) {
        if (view.status != SKYRIM_ECE_DISPATCHED || !view.choice.preview_vertices) return leave(false);
        view.status = view.choice.save_vertices ? SKYRIM_ECE_VERTEX_SAVING : SKYRIM_ECE_VERTEX_PREVIEWED;
        return leave(true);
    }
    if (event == SKYRIM_ECE_REPORT_UNCONFIRMED || event == SKYRIM_ECE_REPORT_CLEANUP_FAILED) {
        quarantine(event == SKYRIM_ECE_REPORT_CLEANUP_FAILED ? SKYRIM_ECE_CLEANUP_FAILED : SKYRIM_ECE_UNCONFIRMED);
        return leave(true);
    }
    if ((event == SKYRIM_ECE_REPORT_REFUSED || event == SKYRIM_ECE_REPORT_UNCHANGED) &&
        view.status != SKYRIM_ECE_GEOMETRY_VERIFIED) {
        discard_draft();
        view.status = event == SKYRIM_ECE_REPORT_UNCHANGED ? SKYRIM_ECE_UNCHANGED : SKYRIM_ECE_REFUSED;
        return leave(true);
    }
    if (!dispatched() || expected == READY_TO_FINISH || expected != (int)event) {
        invalidate(SKYRIM_ECE_REFUSED);
        return leave(false);
    }
    if (event == SKYRIM_ECE_REPORT_GEOMETRY) view.status = SKYRIM_ECE_GEOMETRY_VERIFIED;
    expected = event == SKYRIM_ECE_REPORT_ACTOR_REFRESH ? READY_TO_FINISH : expected + 1;
    return leave(true);
}

bool skyrim_ece_request_vertex_readback(const SkyrimEceScope *s, uint64_t id, bool stored) {
    enter();
    bool current = view.enabled && view.menu_open && !view.quarantined && same_scope(s) && id && view.serial==id &&
        view.status==SKYRIM_ECE_VERTEX_SAVING && view.choice.preview_vertices && view.choice.save_vertices;
    if (current) view.status=stored ? SKYRIM_ECE_VERTEX_SAVED : SKYRIM_ECE_VERTEX_PREVIEWED;
    return leave(current);
}

bool skyrim_ece_request_finish(const SkyrimEceOwner *o, uint64_t id, bool (*finalize)(void *), void *ctx) {
    enter();
    if (!current(o, id)) return leave(false);
    if (view.status != SKYRIM_ECE_GEOMETRY_VERIFIED || expected != READY_TO_FINISH) {
        invalidate(SKYRIM_ECE_REFUSED);
        return leave(false);
    }
    if (!finalize || !finalize(ctx)) {
        quarantine(SKYRIM_ECE_CLEANUP_FAILED);
        return leave(false);
    }
    view.status = SKYRIM_ECE_APPLIED;
    return leave(true);
}
