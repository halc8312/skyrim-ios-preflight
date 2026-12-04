/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_quest.h"
#include "ece_quest_face.h"
#include <stdatomic.h>
#include <string.h>

static _Atomic uint64_t vertex_hint, body_hint, named_hint;

uint64_t skyrim_ece_quest_named_revision_hint(void) {
    return atomic_load_explicit(&named_hint,memory_order_acquire);
}

uint64_t skyrim_ece_quest_body_revision_hint(void) {
    return atomic_load_explicit(&body_hint, memory_order_acquire);
}

uint64_t skyrim_ece_quest_revision_hint(void) {
    return atomic_load_explicit(&vertex_hint, memory_order_acquire);
}

/* The VM commit lock serializes reads and replacement with each other and
 * with an actual VM load/revert. No guest calls or memory allocations while
 * it is held. This process starts with exactly one deployed profile. */
static struct {
    SkyrimVmScope scope;
    uint32_t race;
    unsigned sex;
    uint64_t revision;
    EceVertexRecord record;
    EceBodySliders body;
    uint64_t body_revision;
    EceNamedSliders named;
    uint64_t named_revision;
} saved;

bool skyrim_ece_quest_accept_wire(const SkyrimVmScope *scope, uint32_t race, unsigned sex,
                                  const char *wire, size_t length) {
    return skyrim_ece_quest_accept_if(scope,race,sex,wire,length,NULL,0);
}

bool skyrim_ece_quest_accept_if(const SkyrimVmScope *scope, uint32_t race, unsigned sex,
                                const char *wire, size_t length, bool (*current)(uint64_t), uint64_t serial) {
    if (!scope || !race || sex > 1 || !wire) return false;
    EceQuestFace face;
    if (ece_quest_face_read(wire, length, &face) != ECE_VERTEX_OK) return false;
    EceVertexRecord record = {0};
    if (face.vertices.vertex_num) {
        const EceVertexModel model = sex ? ECE_VERTEX_MODEL_FEMALE : ECE_VERTEX_MODEL_MALE;
        if (ece_vertex_record_encode(&face.vertices, model, &record) != ECE_VERTEX_OK) return false;
    }
    if (!skyrim_vm_commit_begin(scope)) return false;
    if (current && !current(serial)) { skyrim_vm_commit_end(); return false; }
    bool same_owner = saved.scope.epoch == scope->epoch && saved.scope.registry == scope->registry &&
                      saved.race == race && saved.sex == sex;
    /* Clearing the original ECE sculpt removes all vertex rows. A previously
     * authenticated owner must also clear the existing displayed head. A fresh
     * VM with no record still has nothing to replay. */
    if (same_owner && !record.vertices && saved.record.vertices) {
        record.vertices=saved.record.vertices;
        record.scale=1.f;
    }
    bool vertex_changed = !same_owner || memcmp(&saved.record, &record, sizeof record) != 0;
    bool body_changed = !same_owner || memcmp(&saved.body.extra,&face.body.extra,sizeof face.body.extra) || saved.body.present != face.body.present ||
                        saved.body.unsupported != face.body.unsupported ||
                        memcmp(saved.body.delta, face.body.delta, sizeof face.body.delta) != 0;
    bool named_changed = !same_owner || saved.named.limited!=face.named.limited || memcmp(saved.named.state,face.named.state,sizeof face.named.state) ||
                         memcmp(saved.named.value,face.named.value,sizeof face.named.value);
    bool accepted = (!named_changed || saved.named_revision < UINT64_MAX) &&
                    (!vertex_changed || saved.revision < UINT64_MAX) &&
                    (!body_changed || saved.body_revision < UINT64_MAX);
    if (accepted) {
        saved.scope = *scope;
        saved.race = race;
        saved.sex = sex;
        if (named_changed) {
            ++saved.named_revision;
            saved.named=face.named;
            bool active=same_owner && atomic_load_explicit(&named_hint,memory_order_relaxed)!=0;
            for (unsigned i=0;i<ECE_NAMED_COUNT;++i)
                if (face.named.state[i]==1 && face.named.value[i]!=0.f) {active=true;break;}
            atomic_store_explicit(&named_hint,active?saved.named_revision:0,memory_order_release);
        }
        if (vertex_changed) {
            ++saved.revision;
            saved.record = record;
            atomic_store_explicit(&vertex_hint, record.vertices ? saved.revision : 0, memory_order_release);
        }
        if (body_changed) {
            ++saved.body_revision;
            saved.body = face.body;
            atomic_store_explicit(&body_hint, (face.body.present || face.body.extra.count) ? saved.body_revision : 0, memory_order_release);
        }
    }
    skyrim_vm_commit_end();
    return accepted;
}

static bool lock_record(void) {
    SkyrimVmScope now;
    if (!skyrim_vm_scope_current(&now) || !skyrim_vm_commit_begin(&now)) return false;
    if (now.epoch == saved.scope.epoch && now.registry == saved.scope.registry && saved.record.vertices) return true;
    skyrim_vm_commit_end();
    return false;
}

bool skyrim_ece_quest_current(uint32_t race, unsigned sex, uint64_t *revision, EceVertexRecord *record) {
    if (!revision || !record || !lock_record()) return false;
    bool found = saved.race == race && saved.sex == sex;
    if (found) {
        *revision = saved.revision;
        *record = saved.record;
    }
    skyrim_vm_commit_end();
    return found;
}

bool skyrim_ece_quest_matches(uint64_t revision) {
    if (!revision || !lock_record()) return false;
    bool matches = saved.revision == revision;
    skyrim_vm_commit_end();
    return matches;
}

bool skyrim_ece_quest_body_current(uint32_t race, unsigned sex, uint64_t *revision, EceBodySliders *body) {
    SkyrimVmScope now;
    if (!revision || !body || !skyrim_vm_scope_current(&now) || !skyrim_vm_commit_begin(&now)) return false;
    bool found = now.epoch == saved.scope.epoch && now.registry == saved.scope.registry &&
                 saved.race == race && saved.sex == sex && (saved.body.present || saved.body.extra.count);
    if (found) {
        *revision = saved.body_revision;
        *body = saved.body;
    }
    skyrim_vm_commit_end();
    return found;
}

bool skyrim_ece_quest_named_current(uint32_t race,unsigned sex,uint64_t *revision,EceNamedSliders *named) {
    SkyrimVmScope now;
    if (!revision || !named || !skyrim_vm_scope_current(&now) || !skyrim_vm_commit_begin(&now)) return false;
    bool found=now.epoch==saved.scope.epoch && now.registry==saved.scope.registry &&
               saved.race==race && saved.sex==sex && saved.named_revision;
    if (found) { *revision=saved.named_revision; *named=saved.named; }
    skyrim_vm_commit_end();
    return found;
}
