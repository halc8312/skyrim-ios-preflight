/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_quest.h"
#include "mobile_core.h"
#include "rt.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

extern bool skse_ece_quest_read(CPU *, uint32_t, char *, size_t *);
extern bool skse_ece_quest_player(CPU *, uint32_t *, unsigned *, bool *);

typedef struct {
    SkyrimVmScope scope;
    uint32_t race;
    unsigned sex;
    uint64_t deadline, next;
    size_t length;
    char bytes[];
} Replay;

static pthread_mutex_t replay_lock = PTHREAD_MUTEX_INITIALIZER;
static Replay *waiting;
static _Atomic uint64_t serial;
static bool current_replay(uint64_t token) {
    return atomic_load_explicit(&serial,memory_order_acquire)==token;
}
static atomic_bool due;

/* A Papyrus native can run under VM locks. Copy its message synchronously
 * but do not re-enter the registry or mutate geometry from that callback. */
bool skyrim_ece_quest_observe(const SkyrimVmScope *scope, uint32_t race, unsigned sex,
                              const char *wire, size_t length) {
    if (!scope || !race || sex > 1 || !wire || length > ECE_QUEST_FACE_LIMIT) return false;
    EceQuestFace check;
    if (ece_quest_face_read(wire, length, &check) != ECE_VERTEX_OK) return false;
    Replay *r = malloc(sizeof *r + length + 1);
    if (!r) return false;
    *r = (Replay){.scope=*scope, .race=race, .sex=sex, .length=length,
                   .deadline=skyrim_mobile_now()+UINT64_C(30000000000)};
    memcpy(r->bytes, wire, length);
    r->bytes[length]=0;
    if (!skyrim_vm_commit_begin(scope)) { free(r); return false; }
    pthread_mutex_lock(&replay_lock);
    ++serial;
    Replay *previous=waiting;
    waiting=r;
    atomic_store_explicit(&due,true,memory_order_release);
    pthread_mutex_unlock(&replay_lock);
    skyrim_vm_commit_end();
    free(previous);
    return true;
}

void skyrim_ece_quest_pump_replay(CPU *cpu) {
    if (!atomic_load_explicit(&due,memory_order_acquire)) return;
    uint64_t now = skyrim_mobile_now();
    pthread_mutex_lock(&replay_lock);
    Replay *r=waiting;
    if (!r || now < r->next) { pthread_mutex_unlock(&replay_lock); return; }
    uint64_t token=serial;
    waiting=NULL;
    atomic_store_explicit(&due,false,memory_order_release);
    pthread_mutex_unlock(&replay_lock);
    SkyrimVmScope current;
    uint32_t race; unsigned sex; bool preset33;
    bool same_scope = now < r->deadline && skyrim_vm_scope_current(&current) &&
                      current.registry == r->scope.registry && current.epoch == r->scope.epoch;
    bool have_player = same_scope && skse_ece_quest_player(cpu, &race, &sex, &preset33);
    bool same_player = have_player && race == r->race && sex == r->sex;
    char *out = same_player ? malloc(ECE_QUEST_FACE_LIMIT+1) : NULL;
    size_t length=0;
    bool read = out && skse_ece_quest_read(cpu,r->scope.registry,out,&length);
    bool match = read && length==r->length && !memcmp(out,r->bytes,length);
    free(out);
    pthread_mutex_lock(&replay_lock);
    bool newest=token==serial;
    if (newest && same_scope && (!have_player || (same_player && !read))) {
        r->next=now+UINT64_C(250000000);
        waiting=r;
        atomic_store_explicit(&due,true,memory_order_release);
        r=NULL;
    }
    pthread_mutex_unlock(&replay_lock);
    /* The task queue has one game-thread consumer; scope is checked again
     * during publication. A newer movie is checked on its next drain. */
    if (newest && match) skyrim_ece_quest_accept_if(&r->scope,r->race,r->sex,r->bytes,r->length,current_replay,token);
    free(r);
}
