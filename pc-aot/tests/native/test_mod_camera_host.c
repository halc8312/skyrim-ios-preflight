/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_camera_host.h"

#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

uint8_t *MEM;

enum {
    SINGLETON = 0x012E7288, PLAYER = 0x20000, CURRENT = PLAYER + 0x20, TABLE = PLAYER + 0x6C,
    ACTOR_SINGLETON = 0x01B2E8E4, ACTOR = 0x40000, LOADED_STATE = 0x41000,
    ARMS_ROOT = 0x42000, BODY_ROOT = 0x43000, PARENT = 0x44000,
    FRAME = 0x45000, FIRST = FRAME + 0xC8, SECOND = FRAME + 0xD4, ITEMS = 0x46000
};

static void word(uint32_t address, uint32_t value) { memcpy(MEM + address, &value, sizeof value); }

static bool prepare(void) {
    return skyrim_camera_app_observe_cull(SkyrimCameraCullPrepare, FRAME, 0, 0);
}

static void no_probes(unsigned frames) {
    for (unsigned i = 0; i < frames; ++i) assert(!prepare());
}

static void finish(void) {
    skyrim_camera_app_observe_cull(SkyrimCameraCullPrepared, 0, 0, 0);
    skyrim_camera_app_observe_cull(SkyrimCameraCullFinish, 0, 0, 0);
}

static void *other_thread(void *unused) {
    (void)unused;
    skyrim_camera_app_observe_cull(SkyrimCameraCullProducer, 0x698866, BODY_ROOT, 1);
    finish();
    return NULL;
}

int main(void) {
    assert(!skyrim_camera_app_ready());
    assert(!prepare());
    skyrim_camera_app_configure("unsupported");
    assert(!skyrim_camera_app_ready());
    skyrim_camera_app_configure("d97eb0cc0ceef0923d2234d42b382c0d033853356528b271bc043542b1f5e605");
    assert(skyrim_camera_app_ready());
    skyrim_camera_app_observe(PLAYER); /* Memory has not been bound yet. */

    MEM = calloc(1, ACTOR_SINGLETON + 4);
    assert(MEM);
    word(SINGLETON, 0x8000);
    skyrim_camera_app_observe(0x8000);
    word(SINGLETON, PLAYER);
    word(TABLE, 0x30000);
    word(TABLE + 12 * 4, 0x30010);
    word(ACTOR_SINGLETON, ACTOR);
    word(ACTOR + 0x58C, ARMS_ROOT);
    word(ACTOR + 0x44, LOADED_STATE);
    word(LOADED_STATE + 0x20, BODY_ROOT);
    word(ARMS_ROOT + 0x18, PARENT);
    word(BODY_ROOT + 0x18, PARENT);
    word(BODY_ROOT + 0x98, 0x101);

    word(CURRENT, 0x30000);
    skyrim_camera_app_observe(PLAYER + 4);
    skyrim_camera_app_observe(PLAYER);
    skyrim_camera_app_observe(PLAYER); /* Same state: no second line. */
    word(BODY_ROOT + 0x98, 0x100);
    skyrim_camera_app_observe(PLAYER); /* Root changed without a slot change. */
    skyrim_camera_app_observe(PLAYER);
    word(FIRST, ITEMS);
    word(FIRST + 4, 1);
    word(FIRST + 8, 1);
    word(ITEMS, BODY_ROOT);
    skyrim_camera_app_observe_render(FRAME, FIRST, SECOND);
    for (unsigned i = 0; i < 120; ++i) skyrim_camera_app_observe_render(FRAME, FIRST, SECOND);
    word(FIRST + 8, 0);
    word(SECOND, ITEMS);
    word(SECOND + 4, 1);
    word(SECOND + 8, 1);
    word(ITEMS, ARMS_ROOT);
    word(ARMS_ROOT + 0x18, BODY_ROOT);
    for (unsigned i = 0; i < 120; ++i) skyrim_camera_app_observe_render(FRAME, FIRST, SECOND);

    /* Cover substantially more than the launch budget during startup. None
     * of these samples has the attached and culled player body. */
    word(LOADED_STATE + 0x20, 0);
    no_probes(120 * 9);
    word(LOADED_STATE + 0x20, BODY_ROOT);
    no_probes(120); /* attached but clear */
    word(BODY_ROOT + 0x98, 0x101);
    word(BODY_ROOT + 0x18, 0);
    no_probes(120);
    word(BODY_ROOT + 0x18, 7); /* malformed parent */
    no_probes(120);
    word(BODY_ROOT + 0x18, PARENT);
    word(CURRENT, 0x30010); /* other view */
    no_probes(120);
    word(CURRENT, 0x30000);

    assert(prepare()); /* 1: nested frames are discarded */
    assert(!prepare());
    finish();
    no_probes(1799);
    assert(prepare()); /* 2: no longer culled by the end of the frame */
    word(BODY_ROOT + 0x98, 0x100);
    finish();
    word(BODY_ROOT + 0x98, 0x101);
    no_probes(1799);
    assert(prepare()); /* 3: same body reparented during the observation */
    word(BODY_ROOT + 0x18, PARENT + 4);
    finish();
    no_probes(1799);
    assert(prepare()); /* 4: reload replaces the loaded state around the same root */
    word(ACTOR + 0x44, LOADED_STATE + 8);
    word(LOADED_STATE + 8 + 0x20, BODY_ROOT);
    finish();
    no_probes(1799);
    assert(prepare()); /* 5: even a switch away and back invalidates the observation */
    word(CURRENT, 0x30010);
    skyrim_camera_app_observe(PLAYER);
    word(CURRENT, 0x30000);
    skyrim_camera_app_observe(PLAYER);
    finish();

    assert(prepare()); /* 6: new first-person view schedules a fresh sample */
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, other_thread, NULL));
    assert(!pthread_join(thread, NULL));
    skyrim_camera_app_observe_cull(SkyrimCameraCullProducer, 0x698866, ARMS_ROOT, 1);
    skyrim_camera_app_observe_cull(SkyrimCameraCullProducer, 0x698866, BODY_ROOT, 0);
    skyrim_camera_app_observe_cull(SkyrimCameraCullPrepared, 0, 0, 0);
    assert(skyrim_camera_app_observe_cull(SkyrimCameraCullDispatch, 0x69AB11, FIRST, 1));
    skyrim_camera_app_observe_cull(SkyrimCameraCullDecision, 0xB07F04, BODY_ROOT, 1);
    skyrim_camera_app_observe_cull(SkyrimCameraCullDispatched, 0, 0, 0);
    skyrim_camera_app_observe_cull(SkyrimCameraCullFinish, 0, 0, 0);
    no_probes(1799);
    assert(prepare()); /* 7: a later frame in the same view, with a truncated producer */
    for (unsigned i = 0; i < 150; ++i)
        skyrim_camera_app_observe_cull(SkyrimCameraCullProducer, 0x698866, ARMS_ROOT, 1);
    finish();
    no_probes(1799);
    assert(prepare()); /* 8: exact-hit evidence is still sampled after a truncated frame */
    skyrim_camera_app_observe_cull(SkyrimCameraCullProducer, 0x698866, BODY_ROOT, 0);
    finish();
    no_probes(3600);

    word(CURRENT, 0);
    skyrim_camera_app_observe(PLAYER);
    word(CURRENT, 0x30010);
    skyrim_camera_app_observe(PLAYER);
    uint32_t after;
    memcpy(&after, MEM + CURRENT, sizeof after);
    assert(after == 0x30010);
    memcpy(&after, MEM + BODY_ROOT + 0x98, sizeof after);
    assert(after == 0x101);
    free(MEM);
    return 0;
}
