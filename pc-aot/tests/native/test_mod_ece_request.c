/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_request.h"

#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct CPU { unsigned id; };
static const struct CPU cpu = {1}, other = {2};
enum { MENU = 0x20000, ACTOR = 0x30000, BASE = 0x40000 };
static const uint8_t profile[16] = {0x33, 1}, another[16] = {0x33, 2};
static const SkyrimEceChoice slot = {.kind = SKYRIM_ECE_IMPORTED, .index = 40, .digest = {7}, .nose_height = 0.75f};
static const SkyrimEceChoice bundled = {.kind = SKYRIM_ECE_BUNDLED, .digest = {9}, .nose_height = -0.5f};

/* Only the fixture intercepts the monotonic clock. */
static atomic_int seconds = 21;
int test_clock_gettime(clockid_t clk, struct timespec *ts) {
    assert(clk == CLOCK_MONOTONIC);
    ts->tv_sec = atomic_load(&seconds);
    ts->tv_nsec = 0;
    return ts->tv_sec < 0 ? -1 : 0;
}

static SkyrimEceOwner open_menu(void) {
    SkyrimEceScope scope = skyrim_ece_request_snapshot().scope;
    SkyrimEceOwner o;
    assert(skyrim_ece_request_open(&scope, &cpu, MENU, ACTOR, BASE, false, &o));
    assert(o.scope.profile_generation == scope.profile_generation);
    assert(o.scope.menu_generation == scope.menu_generation + 1);
    return o;
}

static SkyrimEceView select_in(SkyrimEceWhen when, const SkyrimEceChoice *c) {
    SkyrimEceView seen = skyrim_ece_request_snapshot(), selected;
    assert(skyrim_ece_request_select(&seen, when, c, &selected));
    assert(selected.status == SKYRIM_ECE_SELECTED && selected.serial && selected.when == when);
    return selected;
}

static SkyrimEceView claim(const SkyrimEceOwner *o, const SkyrimEceChoice *c) {
    SkyrimEceView selected = select_in(SKYRIM_ECE_LIVE_MENU, c), claimed;
    assert(!skyrim_ece_request_claim(o, &claimed));
    assert(skyrim_ece_request_confirm(&selected) && !skyrim_ece_request_confirm(&selected));
    assert(skyrim_ece_request_claim(o, &claimed) && claimed.serial == selected.serial);
    assert(skyrim_ece_request_current(o, claimed.serial));
    assert(!skyrim_ece_request_claim(o, &claimed));
    return claimed;
}

static uint64_t dispatch(const SkyrimEceOwner *o) {
    uint64_t id = claim(o, &slot).serial;
    assert(skyrim_ece_request_dispatch(o, id, &slot));
    assert(!skyrim_ece_request_dispatch(o, id, &slot));
    assert(!skyrim_ece_request_cancel(id) && skyrim_ece_request_current(o, id));
    return id;
}

static void initial(void) {
    SkyrimEceView seen = skyrim_ece_request_snapshot(), selected;
    assert(!seen.enabled && !seen.serial && !seen.menu_open);
    assert(!skyrim_ece_request_select(&seen, SKYRIM_ECE_NEXT_OPEN, &slot, &selected));
    assert(!skyrim_ece_request_bind((const uint8_t[16]){0}));
    assert(skyrim_ece_request_bind(profile));
    seen = skyrim_ece_request_snapshot();
    assert(!skyrim_ece_request_select(&seen, SKYRIM_ECE_LIVE_MENU, &slot, &selected));
    const SkyrimEceChoice invalid[] = {
        {.kind = SKYRIM_ECE_IMPORTED, .digest = {1}},
        {.kind = SKYRIM_ECE_IMPORTED, .index = 41, .digest = {1}},
        {.kind = SKYRIM_ECE_BUNDLED, .index = 10, .digest = {1}},
        {.index = 1, .digest = {1}}, {.kind = SKYRIM_ECE_IMPORTED, .index = 1},
        {.kind = SKYRIM_ECE_IMPORTED, .index = 1, .digest = {1}, .nose_height = NAN},
        {.kind = SKYRIM_ECE_IMPORTED, .index = 1, .digest = {1}, .nose_height = INFINITY},
        {.kind = SKYRIM_ECE_IMPORTED, .index = 1, .digest = {1}, .nose_height = 1.00001f},
        {.kind = SKYRIM_ECE_IMPORTED, .index = 1, .digest = {1}, .nose_height = -1.00001f}
    };
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; ++i)
        assert(!skyrim_ece_request_select(&seen, SKYRIM_ECE_NEXT_OPEN, &invalid[i], &selected));
    selected = select_in(SKYRIM_ECE_NEXT_OPEN, &slot);
    assert(!skyrim_ece_request_confirm(&selected));
    SkyrimEceOwner o = open_menu();
    SkyrimEceView live = skyrim_ece_request_snapshot();
    assert(live.status == SKYRIM_ECE_SELECTED && live.serial == selected.serial && live.menu_open);
    assert(live.when == SKYRIM_ECE_LIVE_MENU && !skyrim_ece_request_confirm(&selected));
    assert(!skyrim_ece_request_claim(&o, &seen));
    assert(!skyrim_ece_request_report(&o, live.serial, SKYRIM_ECE_REPORT_MARK_ACCEPTED));
    selected = live;
    selected.choice.digest[31] ^= 1;
    assert(!skyrim_ece_request_confirm(&selected));
    assert(skyrim_ece_request_confirm(&live));
    assert(skyrim_ece_request_cancel(live.serial));
    assert(!skyrim_ece_request_cancel(live.serial) && !skyrim_ece_request_claim(&o, &seen));
    assert(skyrim_ece_request_close(&o));
    assert(skyrim_ece_request_snapshot().scope.menu_generation == o.scope.menu_generation + 1);
    selected = select_in(SKYRIM_ECE_NEXT_OPEN, &bundled);
    /* An invalid first opening cannot migrate consent to the second. */
    assert(!skyrim_ece_request_open(&selected.scope, &cpu, MENU, BASE, BASE, false, &o));
    o = open_menu();
    assert(!skyrim_ece_request_claim(&o, &live) && !skyrim_ece_request_snapshot().serial);
    assert(skyrim_ece_request_bind(NULL) && !skyrim_ece_request_snapshot().enabled);
}

static void identities(void) {
    assert(skyrim_ece_request_bind(profile));
    SkyrimEceOwner old = open_menu();
    SkyrimEceView selected = select_in(SKYRIM_ECE_LIVE_MENU, &slot);
    assert(skyrim_ece_request_confirm(&selected));
    SkyrimEceOwner o = open_menu(); /* Reused menu/CPU/address, new instance. */
    SkyrimEceView fresh = skyrim_ece_request_snapshot();
    assert(!skyrim_ece_request_close(&old) && !skyrim_ece_request_confirm(&selected));
    assert(!skyrim_ece_request_claim(&o, &fresh));
    assert(!skyrim_ece_request_select(&selected, SKYRIM_ECE_LIVE_MENU, &bundled, &fresh));

    for (int i = 0; i < 4; ++i) {
        uint64_t id = claim(&o, &slot).serial;
        old = o;
        if (i == 0) o.cpu = &other;
        if (i == 1) o.actor += 4;
        if (i == 2) o.base += 4;
        if (i == 3) o.menu += 4;
        assert(!skyrim_ece_request_dispatch(&o, id, &slot) && !skyrim_ece_request_current(&old, id));
        assert(!skyrim_ece_request_snapshot().menu_open);
        o = open_menu();
    }
    for (int i = 0; i < 4; ++i) {
        uint64_t id = claim(&o, &slot).serial;
        SkyrimEceChoice changed = slot;
        if (i == 0) changed.kind = SKYRIM_ECE_BUNDLED;
        if (i == 1) --changed.index;
        if (i == 2) changed.digest[31] ^= 1;
        if (i == 3) changed.nose_height = 0.5f;
        assert(!skyrim_ece_request_dispatch(&o, id, &changed));
        assert(!skyrim_ece_request_dispatch(&o, id, &slot));
        assert(skyrim_ece_request_snapshot().status == SKYRIM_ECE_REFUSED);
    }
    selected = claim(&o, &slot);
    assert(skyrim_ece_request_bind(profile)); /* Load with identical UUID. */
    assert(!skyrim_ece_request_dispatch(&o, selected.serial, &slot));
    assert(skyrim_ece_request_snapshot().scope.profile_generation == o.scope.profile_generation + 1);
    selected = select_in(SKYRIM_ECE_NEXT_OPEN, &bundled);
    assert(skyrim_ece_request_bind(another));
    assert(!skyrim_ece_request_open(&selected.scope, &cpu, MENU, ACTOR, BASE, false, &o));
    o = open_menu();
    fresh = claim(&o, &slot);
    assert(!skyrim_ece_request_cancel(selected.serial) && fresh.serial > selected.serial);
    assert(skyrim_ece_request_cancel(fresh.serial) && !skyrim_ece_request_dispatch(&o, fresh.serial, &slot));
}

static void expiry(void) {
    assert(skyrim_ece_request_bind(profile));
    (void)select_in(SKYRIM_ECE_NEXT_OPEN, &slot);
    seconds += 119;
    SkyrimEceOwner o = open_menu();
    SkyrimEceView selected = skyrim_ece_request_snapshot(), claimed;
    assert(skyrim_ece_request_confirm(&selected));
    ++seconds;
    assert(!skyrim_ece_request_claim(&o, &claimed));
    assert(skyrim_ece_request_snapshot().status == SKYRIM_ECE_EXPIRED);
    for (int i = 0; i < 3; ++i) {
        claimed = claim(&o, &slot);
        if (i == 0) seconds += 120;
        if (i == 1) --seconds;
        if (i == 2) seconds = -1;
        assert(!skyrim_ece_request_dispatch(&o, claimed.serial, &slot));
        assert(skyrim_ece_request_snapshot().status == SKYRIM_ECE_EXPIRED);
    }
    seconds = 301;
}

static unsigned finalized;
static bool finalize(void *ctx) {
    ++finalized;
    return ctx == &finalized;
}

static void completion(void) {
    assert(skyrim_ece_request_bind(profile));
    SkyrimEceOwner o = open_menu();
    uint64_t id = claim(&o, &slot).serial;
    assert(skyrim_ece_request_report(&o, id, SKYRIM_ECE_REPORT_REFUSED));
    assert(!skyrim_ece_request_dispatch(&o, id, &slot));
    id = dispatch(&o);
    assert(skyrim_ece_request_report(&o, id, SKYRIM_ECE_REPORT_UNCHANGED));
    assert(skyrim_ece_request_snapshot().status == SKYRIM_ECE_UNCHANGED);
    id = dispatch(&o);
    assert(skyrim_ece_request_snapshot().status == SKYRIM_ECE_DISPATCHED);
    for (SkyrimEceReport e = SKYRIM_ECE_REPORT_GEOMETRY; e <= SKYRIM_ECE_REPORT_ACTOR_REFRESH; ++e) {
        assert(!skyrim_ece_request_report(&o, id - 1, e));
        assert(skyrim_ece_request_report(&o, id, e));
        assert(skyrim_ece_request_snapshot().status == SKYRIM_ECE_GEOMETRY_VERIFIED);
    }
    assert(!skyrim_ece_request_finish(&o, id - 1, finalize, NULL) && !finalized);
    assert(skyrim_ece_request_finish(&o, id, finalize, &finalized) && finalized == 1);
    assert(!skyrim_ece_request_finish(&o, id, finalize, &finalized) && finalized == 1);
    assert(!skyrim_ece_request_current(&o, id));
    assert(skyrim_ece_request_snapshot().status == SKYRIM_ECE_APPLIED);
    assert(!skyrim_ece_request_claim(&o, &(SkyrimEceView){0}));
    assert(skyrim_ece_request_close(&o) && skyrim_ece_request_snapshot().status == SKYRIM_ECE_IDLE);
}

/* Copying a token to a UI, worker or another guest thread never
 * transfers the right to claim, mutate or finish the operation. */
typedef struct {
    SkyrimEceOwner owner;
    SkyrimEceView view;
    atomic_bool go;
    bool result;
} Race;

static void *impostor(void *arg) {
    Race *r = arg;
    uint64_t id = r->view.serial;
    assert(!skyrim_ece_request_close(&r->owner));
    assert(!skyrim_ece_request_claim(&r->owner, &r->view));
    assert(!skyrim_ece_request_current(&r->owner, id));
    assert(!skyrim_ece_request_dispatch(&r->owner, id, &slot));
    assert(!skyrim_ece_request_report(&r->owner, id, SKYRIM_ECE_REPORT_GEOMETRY));
    return NULL;
}

static void *reset(void *arg) {
    (void)arg;
    skyrim_ece_request_reset_menu();
    return NULL;
}

/* A reset that arrives during cleanup must see a complete operation.
 * The inverse ordering is exercised by the reset failure process. */
static atomic_bool finalizing, resetting, cleared;
static void *reset_during_cleanup(void *arg) {
    (void)arg;
    while (!atomic_load(&finalizing)) sched_yield();
    atomic_store(&resetting, true);
    skyrim_ece_request_reset_menu();
    assert(atomic_load(&cleared));
    return NULL;
}
static bool clear_during_reset(void *ctx) {
    (void)ctx;
    atomic_store(&finalizing, true);
    while (!atomic_load(&resetting)) sched_yield();
    atomic_store(&cleared, true);
    return true;
}

static void *cancel_racer(void *arg) {
    Race *r = arg;
    while (!atomic_load(&r->go)) sched_yield();
    r->result = skyrim_ece_request_cancel(r->view.serial);
    return NULL;
}

static void *select_racer(void *arg) {
    Race *r = arg;
    SkyrimEceView selected;
    while (!atomic_load(&r->go)) sched_yield();
    r->result = skyrim_ece_request_select(&r->view, SKYRIM_ECE_LIVE_MENU, &bundled, &selected);
    return NULL;
}

static void *snapshots(void *arg) {
    Race *r = arg;
    uint64_t generation = 0;
    do {
        SkyrimEceView v = skyrim_ece_request_snapshot();
        assert(v.scope.profile_generation >= generation);
        generation = v.scope.profile_generation;
        if (!v.serial) continue;
        const bool second = !memcmp(v.scope.profile, another, sizeof another);
        assert(second || !memcmp(v.scope.profile, profile, sizeof profile));
        const SkyrimEceChoice *c = second ? &bundled : &slot;
        assert(v.choice.index == c->index && v.choice.kind == c->kind && v.choice.nose_height == c->nose_height);
        assert(!memcmp(c->digest, v.choice.digest, sizeof c->digest));
    } while (!atomic_load(&r->go));
    return NULL;
}

static void races(void) {
    assert(skyrim_ece_request_bind(profile));
    Race r = {.owner = open_menu()};
    r.view = select_in(SKYRIM_ECE_LIVE_MENU, &slot);
    assert(skyrim_ece_request_confirm(&r.view));
    pthread_t t;
    assert(!pthread_create(&t, NULL, impostor, &r) && !pthread_join(t, NULL));
    assert(skyrim_ece_request_claim(&r.owner, &r.view));
    assert(!pthread_create(&t, NULL, impostor, &r) && !pthread_join(t, NULL));
    assert(skyrim_ece_request_cancel(r.view.serial));

    for (int i = 0; i < 80; ++i) {
        r.view = skyrim_ece_request_snapshot();
        atomic_store(&r.go, false);
        assert(!pthread_create(&t, NULL, select_racer, &r));
        atomic_store(&r.go, true);
        SkyrimEceView selected;
        bool won = skyrim_ece_request_select(&r.view, SKYRIM_ECE_LIVE_MENU, &slot, &selected);
        assert(!pthread_join(t, NULL) && won != r.result);
        assert(skyrim_ece_request_snapshot().status == SKYRIM_ECE_COLLISION);
        assert(!skyrim_ece_request_claim(&r.owner, &selected));

        r.view = claim(&r.owner, &slot);
        atomic_store(&r.go, false);
        assert(!pthread_create(&t, NULL, cancel_racer, &r));
        atomic_store(&r.go, true);
        won = skyrim_ece_request_dispatch(&r.owner, r.view.serial, &slot);
        assert(!pthread_join(t, NULL) && won != r.result);
        if (won) assert(skyrim_ece_request_report(&r.owner, r.view.serial, SKYRIM_ECE_REPORT_REFUSED));
        else assert(skyrim_ece_request_snapshot().status == SKYRIM_ECE_CANCELLED);
    }
    atomic_store(&r.go, false);
    assert(!pthread_create(&t, NULL, snapshots, &r));
    for (int i = 0; i < 1000; ++i) {
        const bool second = i & 1;
        assert(skyrim_ece_request_bind(second ? another : profile));
        (void)select_in(SKYRIM_ECE_NEXT_OPEN, second ? &bundled : &slot);
        (void)open_menu();
    }
    atomic_store(&r.go, true);
    assert(!pthread_join(t, NULL));
    skyrim_ece_request_reset_menu();
    r.view = select_in(SKYRIM_ECE_NEXT_OPEN, &slot);
    assert(!pthread_create(&t, NULL, reset, NULL) && !pthread_join(t, NULL));
    SkyrimEceView current = skyrim_ece_request_snapshot();
    assert(current.scope.menu_generation == r.view.scope.menu_generation + 1);
    assert(current.scope.profile_generation == r.view.scope.profile_generation && current.enabled);
    assert(current.status == SKYRIM_ECE_DROPPED && !current.menu_open && !current.serial);
    r.owner = open_menu();
    r.view = claim(&r.owner, &slot);
    assert(!pthread_create(&t, NULL, reset, NULL) && !pthread_join(t, NULL));
    assert(!skyrim_ece_request_dispatch(&r.owner, r.view.serial, &slot));
    r.owner = open_menu();
    uint64_t id = dispatch(&r.owner);
    for (SkyrimEceReport e = SKYRIM_ECE_REPORT_GEOMETRY; e <= SKYRIM_ECE_REPORT_ACTOR_REFRESH; ++e)
        assert(skyrim_ece_request_report(&r.owner, id, e));
    assert(!pthread_create(&t, NULL, reset_during_cleanup, NULL));
    assert(skyrim_ece_request_finish(&r.owner, id, clear_during_reset, NULL));
    assert(!pthread_join(t, NULL));
    current = skyrim_ece_request_snapshot();
    assert(!current.menu_open && !current.quarantined && current.status == SKYRIM_ECE_IDLE);
}

/* Each complete failure gets a new process. Switching profiles,
 * stopping a menu or receiving another callback cannot clear it. */
static void failure(const char *fault) {
    assert(skyrim_ece_request_bind(profile));
    SkyrimEceOwner o = open_menu();
    uint64_t id = dispatch(&o);
    if (!strcmp(fault, "close")) assert(skyrim_ece_request_close(&o));
    else if (!strcmp(fault, "reset")) {
        pthread_t t;
        assert(!pthread_create(&t, NULL, reset, NULL) && !pthread_join(t, NULL));
    }
    else if (!strcmp(fault, "load")) assert(!skyrim_ece_request_bind(profile));
    else if (!strcmp(fault, "expiry")) seconds += 120;
    else if (!strcmp(fault, "collision")) {
        SkyrimEceView seen = skyrim_ece_request_snapshot(), selected;
        assert(!skyrim_ece_request_select(&seen, SKYRIM_ECE_LIVE_MENU, &bundled, &selected));
    } else if (!strcmp(fault, "actor")) {
        o.actor += 8;
        assert(!skyrim_ece_request_current(&o, id));
    } else if (!strcmp(fault, "cleanup"))
        assert(skyrim_ece_request_report(&o, id, SKYRIM_ECE_REPORT_CLEANUP_FAILED));
    else if (!strcmp(fault, "unconfirmed"))
        assert(skyrim_ece_request_report(&o, id, SKYRIM_ECE_REPORT_UNCONFIRMED));
    else if (!strcmp(fault, "early"))
        assert(!skyrim_ece_request_report(&o, id, SKYRIM_ECE_REPORT_UI_REFRESH));
    else {
        assert(skyrim_ece_request_report(&o, id, SKYRIM_ECE_REPORT_GEOMETRY));
        if (!strcmp(fault, "publication"))
            assert(!skyrim_ece_request_report(&o, id, SKYRIM_ECE_REPORT_MARK_ACCEPTED));
        else {
            assert(skyrim_ece_request_report(&o, id, SKYRIM_ECE_REPORT_UI_REFRESH));
            if (!strcmp(fault, "missing_mark"))
                assert(!skyrim_ece_request_report(&o, id, SKYRIM_ECE_REPORT_ACTOR_REFRESH));
            else {
                assert(skyrim_ece_request_report(&o, id, SKYRIM_ECE_REPORT_MARK_ACCEPTED));
                if (!strcmp(fault, "duplicate"))
                    assert(!skyrim_ece_request_report(&o, id, SKYRIM_ECE_REPORT_MARK_ACCEPTED));
                else if (!strcmp(fault, "missing_refresh"))
                    assert(!skyrim_ece_request_finish(&o, id, finalize, NULL));
                else {
                    assert(skyrim_ece_request_report(&o, id, SKYRIM_ECE_REPORT_ACTOR_REFRESH));
                    if (!strcmp(fault, "missing_cleanup"))
                        assert(!skyrim_ece_request_finish(&o, id, NULL, NULL));
                    else {
                        assert(!strcmp(fault, "failed_cleanup"));
                        assert(!skyrim_ece_request_finish(&o, id, finalize, NULL));
                    }
                }
            }
        }
    }
    SkyrimEceView v = skyrim_ece_request_snapshot();
    assert(v.quarantined && !skyrim_ece_request_current(&o, id));
    assert(v.status == (strstr(fault, "cleanup") ? SKYRIM_ECE_CLEANUP_FAILED : SKYRIM_ECE_UNCONFIRMED));
    assert(!skyrim_ece_request_finish(&o, id, finalize, &finalized));
    assert(finalized == (unsigned)!strcmp(fault, "failed_cleanup"));
    assert(!skyrim_ece_request_bind(NULL) && !skyrim_ece_request_bind(another));
    v = skyrim_ece_request_snapshot();
    assert(v.quarantined && !skyrim_ece_request_select(&v, SKYRIM_ECE_NEXT_OPEN, &slot, &v));
}

static void edited_vertices(void) {
    SkyrimEceOwner o;
    SkyrimEceView v, selected;
    assert(skyrim_ece_request_bind(profile));
    v = skyrim_ece_request_snapshot();
    assert(skyrim_ece_request_open(&v.scope,&cpu,MENU,ACTOR,BASE,true,&o));
    skyrim_ece_request_vertex_available(&o,true);
    v = skyrim_ece_request_snapshot();
    SkyrimEceChoice draft = {.kind=SKYRIM_ECE_VERTEX_DRAFT,.digest={1},.preview_vertices=true,.save_vertices=true,
                             .face={.present=1}};
    uint8_t original[] = {1,2,3};
    assert(!skyrim_ece_request_select(&v,SKYRIM_ECE_LIVE_MENU,&draft,&selected));
    assert(!skyrim_ece_request_apply_vertex_draft(&v,&draft,original,SKYRIM_ECE_SLOT_LIMIT+1));
    assert(skyrim_ece_request_apply_vertex_draft(&v,&draft,original,sizeof original));
    original[0] = 9;
    v = skyrim_ece_request_snapshot();
    size_t length = 1;
    assert(!skyrim_ece_request_take_vertex_draft(&o,v.serial,&length) && !length);
    assert(skyrim_ece_request_claim(&o,&selected));
    assert(!skyrim_ece_request_take_vertex_draft(&o,selected.serial+1,&length) && !length);
    uint8_t *copy = skyrim_ece_request_take_vertex_draft(&o,selected.serial,&length);
    assert(copy && length == 3 && copy[0] == 1 && copy[2] == 3);
    free(copy);
    assert(!skyrim_ece_request_take_vertex_draft(&o,selected.serial,&length) && !length);
    assert(skyrim_ece_request_cancel(selected.serial));
    v = skyrim_ece_request_snapshot();
    assert(skyrim_ece_request_apply_vertex_draft(&v,&draft,original,sizeof original));
    assert(skyrim_ece_request_close(&o));
    assert(!skyrim_ece_request_apply_vertex_draft(&v,&draft,original,sizeof original));
    assert(!skyrim_ece_request_take_vertex_draft(&o,selected.serial,&length));
}

int main(int argc, char **argv) {
    if (argc == 2) failure(argv[1]);
    else {
        assert(argc == 1);
        initial();
        identities();
        expiry();
        completion();
        races();
        edited_vertices();
    }
    return 0;
}
