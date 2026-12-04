/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_quest.h"
#include "mod_ece_request.h"
#include "rt.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static CPU cpu;
static SkyrimEceView view = {.enabled = true, .scope.profile_generation = 4};
static uint64_t now = 1;
static bool nose33, limited, unreadable, change_on_second_read;
static unsigned reads, sends, sex = 1;
static uint32_t race = 0x13746;
static char original[ECE_QUEST_FACE_LIMIT + 1], queued[ECE_QUEST_FACE_LIMIT + 1];
CPU *rt_current_cpu(void) { return &cpu; }
SkyrimEceView skyrim_ece_request_snapshot(void) { return view; }
uint64_t skyrim_mobile_now(void) { return now; }
bool skse_ece_quest_player(CPU *c, uint32_t *id, unsigned *s, bool *n) {
    assert(c == &cpu);
    *id = race; *s = sex; *n = nose33; return true;
}
int skse_ece_quest_menu_mode(CPU *c) { assert(c == &cpu); return limited?1:2; }
bool skse_ece_quest_limited(CPU *c) { assert(c == &cpu); return limited; }
bool skse_ece_quest_read(CPU *c, uint32_t registry, char *out, size_t *n) {
    assert(c == &cpu && registry == 0x112200);
    if (unreadable) return false;
    if (++reads == 2 && change_on_second_read) strcat(original, ",70,1");
    *n = strlen(original); memcpy(out, original, *n + 1); return true;
}
bool skse_ece_quest_send(CPU *c, uint32_t registry, const char *s) {
    assert(c == &cpu && registry == 0x112200 && strlen(s) <= ECE_QUEST_FACE_LIMIT);
    strcpy(queued, s); ++sends; return true;
}
static void load(const char *record) {
    skyrim_ece_quest_cancel_edit(); strcpy(original, record); queued[0] = 0; reads = sends = 0;
    change_on_second_read = unreadable = limited = false; nose33 = true;
}
int main(void) {
    skyrim_vm_epoch_registered(0x112200);
    SkyrimVmScope scope;
    assert(skyrim_vm_scope_current(&scope));
    const char *neutral="version,2,51,0";
    const char *changed="version,2,51,0.25";
    assert(skyrim_ece_quest_accept_wire(&scope,race,sex,neutral,strlen(neutral)));
    assert(!skyrim_ece_quest_named_revision_hint());
    assert(skyrim_ece_quest_accept_wire(&scope,race,sex,changed,strlen(changed)));
    uint64_t moved=skyrim_ece_quest_named_revision_hint();
    assert(moved);
    assert(skyrim_ece_quest_accept_wire(&scope,race,sex,neutral,strlen(neutral)));
    assert(skyrim_ece_quest_named_revision_hint()>moved);
    load("version,2,51,1.75,77,2e-2");
    assert(!skyrim_ece_quest_edit_named(&cpu,51,50) && sends==0);
    assert(!skyrim_ece_quest_edit_named_scaled(&cpu,51,-150) && sends==1);
    assert(strstr(queued,"51,-1.50") && strstr(queued,"77,2e-2"));
    strcpy(original,queued);
    assert(skyrim_ece_quest_edit_named_scaled(&cpu,51,-150));
    load("version,2,51,0.25,99998,0");
    assert(!skyrim_ece_quest_edit_named_scaled(&cpu,51,150) && sends==0);
    load("version,2,51,0.25");
    limited=true;
    assert(!skyrim_ece_quest_edit_named_scaled(&cpu,51,150) && sends==0);
    load("version,2,12,0.3,77,2e-2");
    assert(!skyrim_ece_quest_edit_hair(&cpu, 255) && sends == 1);
    assert(!skyrim_ece_quest_edit_hair(&cpu, 255) && sends == 1);
    assert(!skyrim_ece_quest_edit_body(&cpu, 902, 2) && sends == 1);
    assert(!strcmp(queued,"version,2,12,0.3,77,2e-2,-46,255"));
    strcpy(original, queued);
    assert(skyrim_ece_quest_edit_hair(&cpu, 255) && sends == 1);
    assert(skyrim_ece_quest_edit_hair(&cpu, 255) && sends == 1);
    load("version,2,12,0.3"); unreadable = true;
    assert(!skyrim_ece_quest_edit_hair(&cpu, 255) && !sends);
    unreadable = false; change_on_second_read = true;
    assert(!skyrim_ece_quest_edit_hair(&cpu, 255) && !sends);
    load(""); nose33 = false;
    /* A native single-field edit is limited. An initialized empty quest
     * can receive it while preserving the character's stock nose. */
    assert(!skyrim_ece_quest_edit_hair(&cpu, 0) && sends == 1);
    assert(strlen(queued)>32 && strstr(queued,",99998, 0"));
    strcpy(original, queued); assert(skyrim_ece_quest_edit_hair(&cpu, 0));
    assert(!skyrim_ece_quest_edit_body(&cpu, 902, 2)); strcpy(original,queued);
    assert(skyrim_ece_quest_edit_body(&cpu, 902, 2));
    EceBodySliders body; uint64_t revision = 0;
    assert(skyrim_ece_quest_body_current(race, sex, &revision, &body) && (body.present & 1));
    assert(!skyrim_ece_quest_body_current(race, !sex, &revision, &body));
    load("version,2,12,0.3"); nose33 = false; limited = true;
    assert(!skyrim_ece_quest_edit_hair(&cpu, 255) && !sends); /* never downgrade a full record */
    load("version,2,11,0.1");
    EceSlotVertices vs = {.version_two=true,.vertex_num=996,.records=1,.nonzero=1};
    vs.offset[3] = (EceVertexOffset){true, 1, -2, 3};
    assert(!skyrim_ece_quest_edit_vertices(&cpu, &vs) && sends == 1);
    strcpy(original, queued); assert(skyrim_ece_quest_edit_vertices(&cpu, &vs));
    EceVertexRecord vertices;
    assert(skyrim_ece_quest_current(race, sex, &revision, &vertices));
    assert(vertices.vertices == 996 && skyrim_ece_quest_matches(revision));
    assert(!skyrim_ece_quest_edit_hair(&cpu, 1234)); strcpy(original, queued);
    assert(skyrim_ece_quest_edit_hair(&cpu, 1234) && skyrim_ece_quest_matches(revision));
    assert(!skyrim_ece_quest_edit_body(&cpu, 904, -2));
    skyrim_vm_epoch_before_revert(SKYRIM_VM_REVERT_LOAD);
    assert(!skyrim_ece_quest_edit_body(&cpu, 904, -2) && !skyrim_ece_quest_matches(revision));
    view.enabled=false; skyrim_vm_epoch_after_load(1);
    assert(!skyrim_ece_quest_edit_hair(&cpu,0));
    return 0;
}
