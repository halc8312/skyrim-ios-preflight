/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_quest.h"
#include "mod_ece_request.h"
#include "mobile_core.h"
#include "rt.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* These run on the calling game's thread and own no TES or VM pointer
 * between invocations. The quest setter is asynchronous. */
extern bool skse_ece_quest_player(CPU *, uint32_t *, unsigned *, bool *);
extern bool skse_ece_quest_limited(CPU *);
extern int skse_ece_quest_menu_mode(CPU *);
extern bool skse_ece_quest_read(CPU *, uint32_t, char *, size_t *);
extern bool skse_ece_quest_send(CPU *, uint32_t, const char *);

enum QuestEditKind { HAIR, BODY, BODY_SCALED, NAMED, NAMED_SCALED, VERTICES };
typedef struct {
    enum QuestEditKind kind;
    uint32_t id;
    int value;
    const EceSlotVertices *vertices;
} QuestChange;
typedef struct {
    SkyrimVmScope vm;
    uint64_t profile, cancel;
    uint32_t race;
    unsigned sex;
} QuestOwner;

static _Atomic uint64_t cancel_serial;
static atomic_flag working = ATOMIC_FLAG_INIT;
static struct {
    QuestOwner owner;
    QuestChange change;
    EceSlotVertices vertices;
    char *wire;
    size_t size;
    uint64_t sent_at;
} pending;

void skyrim_ece_quest_cancel_edit(void) {
    /* Revert can call this under the VM lock. Avoid a guest call or lock
     * acquisition here. The sole committer releases the native allocation. */
    atomic_fetch_add_explicit(&cancel_serial, 1, memory_order_acq_rel);
}

static bool capture(CPU *cpu, QuestOwner *owner, bool *preset33) {
    SkyrimEceView view = skyrim_ece_request_snapshot();
    return view.enabled && !view.quarantined && (owner->profile = view.scope.profile_generation) &&
           skyrim_vm_scope_current(&owner->vm) &&
           skse_ece_quest_player(cpu, &owner->race, &owner->sex, preset33);
}

static bool same_owner(const QuestOwner *a, const QuestOwner *b) {
    return a->profile == b->profile && a->cancel == b->cancel && a->race == b->race && a->sex == b->sex &&
           a->vm.epoch == b->vm.epoch && a->vm.registry == b->vm.registry;
}

static bool current(CPU *cpu, const QuestOwner *owner) {
    QuestOwner check = {.cancel = atomic_load_explicit(&cancel_serial, memory_order_acquire)};
    bool ignored;
    return capture(cpu, &check, &ignored) && same_owner(owner, &check);
}

static bool same_change(const QuestChange *a, const QuestChange *b) {
    if (a->kind != b->kind || a->id != b->id || a->value != b->value) return false;
    if (a->kind != VERTICES) return true;
    return a->vertices->vertex_num == b->vertices->vertex_num &&
           memcmp(a->vertices->offset, b->vertices->offset, sizeof a->vertices->offset) == 0;
}

static void forget(void) {
    free(pending.wire);
    pending.wire = NULL;
}

static char *merge(const QuestOwner *owner, const QuestChange *change, const char *data,
                   size_t length, bool preset33, bool limited, size_t *size) {
    EceQuestFace face = {0};
    if (length && ece_quest_face_read(data, length, &face) != ECE_VERTEX_OK) return NULL;
    /* A normal, previously recorded full preset retains its original nose
     * policy. A newly authored native edit is deliberately limited: the four
     * operations below cannot change the stock nose/preset selector. ECE's
     * real loader recognizes its limited-record marker for exactly this
     * case. Only create it after reading a genuinely empty initialized quest;
     * never synthesize that state on a missing read or downgrade a full save. */
    if (length && !preset33 && !face.limited_menu) return NULL;
    unsigned model = owner->sex ? ECE_VERTEX_MODEL_FEMALE : ECE_VERTEX_MODEL_MALE;
    if (change->kind == VERTICES && (!change->vertices || !change->vertices->version_two ||
                                    change->vertices->vertex_num != model)) return NULL;
    char seed[130];
    if (!length) {
        /* Start with a value being explicitly edited. The upstream script
         * searches the final 32 characters only when length exceeds 32.
         * Whitespace before this first numeric value is accepted by both
         * original readers, including for short limited-mode records. */
        const char *suffix = limited || !preset33 ? ",99998, 0" : "";
        int n;
        if (change->kind == VERTICES)
            n = snprintf(seed, sizeof seed, "version,2,800,           0,-800,%u%s", model, suffix);
        else
            n = snprintf(seed, sizeof seed, "version,2,%d,                   0%s",
                         change->kind == HAIR ? -46 : (int)change->id, suffix);
        if (n < 1 || (size_t)n >= sizeof seed) return NULL;
        data = seed;
        length = (size_t)n;
    }
    char *wire = NULL;
    EceVertexStatus status;
    if (change->kind == HAIR)
        status = ece_quest_face_replace_hair(data, length, change->id, &wire, size);
    else if (change->kind==NAMED || change->kind==NAMED_SCALED)
        status=ece_quest_face_replace_named_scaled(data,length,change->id,change->value,
                                                   change->kind==NAMED_SCALED?2:1,&wire,size);
    else if (change->kind == BODY || change->kind == BODY_SCALED)
        status = ece_quest_face_replace_body_scaled(data,length,change->id,change->value,
                                                    change->kind==BODY_SCALED?2:1,&wire,size);
    else
        status = ece_quest_face_replace_vertices(data, length, change->vertices, &wire, size);
    return status == ECE_VERTEX_OK ? wire : NULL;
}

static bool edit(CPU *cpu, const QuestChange *change) {
    if (!cpu || rt_current_cpu() != cpu || atomic_flag_test_and_set_explicit(&working, memory_order_acquire))
        return false;
    bool accepted = false, preset33;
    char *snapshot = NULL, *confirmation = NULL;
    QuestOwner owner = {.cancel = atomic_load_explicit(&cancel_serial, memory_order_acquire)};
    if (!capture(cpu, &owner, &preset33)) goto done;
    if(change->kind==NAMED_SCALED && skse_ece_quest_menu_mode(cpu)!=2) goto done;
    uint64_t now = skyrim_mobile_now();
    if (pending.wire && (!same_owner(&owner, &pending.owner) ||
        now - pending.sent_at >= UINT64_C(25000000000))) forget();
    if (pending.wire && !same_change(&pending.change, change)) goto done;
    snapshot = malloc(ECE_QUEST_FACE_LIMIT + 1);
    size_t length = 0;
    if (!snapshot || !skse_ece_quest_read(cpu, owner.vm.registry, snapshot, &length) ||
        length > ECE_QUEST_FACE_LIMIT || !current(cpu, &owner)) goto done;

    if (pending.wire) {
        if (length == pending.size && !memcmp(snapshot, pending.wire, length) &&
            skyrim_ece_quest_accept_wire(&owner.vm, owner.race, owner.sex, snapshot, length)) {
            accepted = true;
            forget();
        }
        goto done;
    }
    size_t size = 0;
    char *wire = merge(&owner, change, snapshot, length, preset33,
                       !length && skse_ece_quest_limited(cpu), &size);
    if (!wire) goto done;
    if (length == size && !memcmp(snapshot, wire, size)) {
        accepted = current(cpu, &owner) &&
                   skyrim_ece_quest_accept_wire(&owner.vm, owner.race, owner.sex, snapshot, length);
        free(wire);
        goto done;
    }
    /* The main VM value and the array are two distinct engine variables.
     * Read again immediately before sending; refuse an in-flight change. */
    confirmation = malloc(ECE_QUEST_FACE_LIMIT + 1);
    size_t second = 0;
    if (!confirmation || !skse_ece_quest_read(cpu, owner.vm.registry, confirmation, &second) ||
        second != length || memcmp(snapshot, confirmation, length) || !current(cpu, &owner) ||
        !skse_ece_quest_send(cpu, owner.vm.registry, wire)) {
        free(wire);
        goto done;
    }
    pending.owner = owner;
    pending.change = *change;
    if (change->kind == VERTICES) {
        pending.vertices = *change->vertices;
        pending.change.vertices = &pending.vertices;
    }
    pending.wire = wire;
    pending.size = size;
    pending.sent_at = now;
done:
    free(confirmation);
    free(snapshot);
    atomic_flag_clear_explicit(&working, memory_order_release);
    return accepted;
}

bool skyrim_ece_quest_edit_hair(CPU *cpu, uint32_t rgb) {
    return rgb <= 0xffffff && edit(cpu, &(QuestChange){.kind = HAIR, .id = rgb});
}

bool skyrim_ece_quest_edit_body(CPU *cpu, unsigned id, int value) {
    int limit = ece_body_limit(id);
    return limit && value >= -limit && value <= limit &&
           edit(cpu, &(QuestChange){.kind = BODY, .id = id, .value = value});
}

bool skyrim_ece_quest_edit_body_scaled(CPU *cpu,unsigned id,int value) {
    int limit=2*ece_body_limit(id);
    return limit && value>=-limit && value<=limit && edit(cpu,&(QuestChange){.kind=BODY_SCALED,.id=id,.value=value});
}

bool skyrim_ece_quest_edit_vertices(CPU *cpu, const EceSlotVertices *vertices) {
    return vertices && edit(cpu, &(QuestChange){.kind = VERTICES, .vertices = vertices});
}

bool skyrim_ece_quest_edit_named(CPU *cpu, unsigned id, int hundredths) {
    return ece_named_index(id) >= 0 && hundredths >= -100 && hundredths <= 100 &&
           edit(cpu, &(QuestChange){.kind = NAMED, .id = id, .value = hundredths});
}
bool skyrim_ece_quest_edit_named_scaled(CPU *cpu,unsigned id,int value) {
    return ece_named_index(id)>=0 && value>=-200 && value<=200 &&
           edit(cpu,&(QuestChange){.kind=NAMED_SCALED,.id=id,.value=value});
}
