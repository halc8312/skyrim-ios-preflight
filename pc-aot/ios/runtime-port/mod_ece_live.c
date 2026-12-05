/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_live.h"
#include "mod_ece_race.h"
#include "mod_ece_body_config.h"
#include "mod_ece_menu.h"
#include "mod_ece_quest.h"
#include "mod_ece_shortcut.h"
#include "ece_quest_face.h"
#include "mod_ece_trial.h"
#include "mod_ece_slot.h"
#include "mod_ece_tri_host.h"
#include "mod_deploy.h"
#include "ece_nose_edit.h"
#include "ece_geometry_lease.h"
#include "ece_vertex_record.h"
#include "ece_extra_preview.h"
#include "ece_tri_file.h"
#include "mod_ece_named.h"
#include <math.h>
#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <time.h>
#include <pthread.h>
#include "ece_tri_lease_stock.h"
#include "rt.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>

static struct {
    uint8_t profile[16];
    int profile_fd, data_fd;
    SkyrimEceHashBytes hash;
    bool configured, enabled, ygnord;
    unsigned body_groups,named_scale,named_step;
    EceBodyConfig *body_config[SKYRIM_ECE_BODY_GROUPS];
} launch;
static _Thread_local struct {
    SkyrimEceOwner owner;
    SkyrimEceView claimed;
    SkyrimEceCommit op;
    SkyrimEceFaceCommit face;
    EceNoseTarget target;
    uint32_t movie_root, morphs, rows, row_index, head_part;
    int marker;
    bool busy, changed, marked;
} live;

bool skyrim_ece_live_configure(const uint8_t id[16], int p, int d, SkyrimEceHashBytes hash) {
    if (launch.configured || !id || p < 0 || d < 0 || !hash || !skyrim_ece_trial_clear(p)) return false;
    int a = dup(p), b = dup(d);
    if (a < 0 || b < 0) { if (a >= 0) close(a); if (b >= 0) close(b); return false; }
    memcpy(launch.profile,id,16); launch.profile_fd=a; launch.data_fd=b;
    launch.named_scale=skyrim_ece_profile_slider_options(b,hash,&launch.named_step);
#ifdef SKYRIM_IOS_MOD_HOOKS
    unsigned factor=launch.named_scale;
    skyrim_ece_shortcut_set_slider_scale(factor);
    if (skyrim_ece_profile_body_assignment(b,hash)) {
        for (unsigned group=SKYRIM_ECE_REFERENCE_HUMAN;group<=SKYRIM_ECE_REFERENCE_ORC;++group)
            if (skyrim_ece_profile_slider_matches(b,(SkyrimEceReferenceGroup)group,hash))
                launch.body_groups |= 1u<<group;
    } else {
        for (unsigned g=SKYRIM_ECE_REFERENCE_HUMAN;g<=SKYRIM_ECE_REFERENCE_ORC;++g) {
            uint8_t *ini=NULL;
            size_t length=0;
            if (skyrim_ece_profile_more_body(b,(SkyrimEceReferenceGroup)g,hash,&ini,&length)) {
                launch.body_config[g]=ece_body_config_parse(ini,length);
                if(launch.body_config[g]) {
                    if(factor==2) ece_body_config_range(launch.body_config[g],factor);
                    launch.body_groups |= 1u<<g;
                }
            }
            free(ini);
        }
    }
    uint8_t *beast=NULL;
    size_t length=0;
    if(skyrim_ece_profile_beast_body(b,hash,&beast,&length)) {
        launch.body_config[SKYRIM_ECE_BODY_BEAST]=ece_body_config_parse(beast,length);
        if(launch.body_config[SKYRIM_ECE_BODY_BEAST]) {
            if(factor==2) ece_body_config_range(launch.body_config[SKYRIM_ECE_BODY_BEAST],factor);
            launch.body_groups |= 1u<<SKYRIM_ECE_BODY_BEAST;
        }
    }
    free(beast);
#endif
    launch.ygnord=skyrim_ece_profile_ygnord(b,hash);
    launch.hash=hash; launch.configured=true;
    return true;
}
int skyrim_ece_body_text_fd(const char *language) {
    return language && launch.configured ? skyrim_ece_profile_text_fd(launch.data_fd,language):-1;
}
bool skyrim_ece_live_enable(void) {
    if (!launch.configured || launch.enabled || !skyrim_ece_request_bind(launch.profile)) return false;
    launch.enabled=true;
    return true;
}
static void clear_world_heads(void);
static void cancel_vertex_save(void);
static void cancel_named_save(bool retire);
#ifdef SKYRIM_IOS_ECE_HEAD_EXPORT
static void retire_head_export(void);
#endif

void skyrim_ece_live_retire(void *unused, uint64_t previous) {
    (void)unused; (void)previous;
#ifdef SKYRIM_IOS_ECE_HEAD_EXPORT
    retire_head_export();
#endif
    clear_world_heads();
    cancel_vertex_save();
    cancel_named_save(true);
    if (launch.enabled) skyrim_ece_request_bind(launch.profile);
}

/* The supported POSIX runtime reserves the complete guest mapping RW at
 * launch. Only its first 64 KiB is PROT_NONE. Bound guest offsets before
 * translation. Stock objects still need their own lifetime checks. */
static bool read_guest(void *ctx, uint32_t a, void *out, size_t n) {
    (void)ctx;
    if (!MEM || !out || !n || a < 0x10000 || a >= GUEST_VA_END || n > GUEST_VA_END-a) return false;
    memcpy(out, MEM+a, n);
    return true;
}
static bool field(uint32_t a, unsigned off, void *out, size_t n) {
    return a >= 0x10000 && a < GUEST_VA_END && off < GUEST_VA_END-a && read_guest(NULL,a+off,out,n);
}
static bool w32(uint32_t a, unsigned off, uint32_t *out) {
    return !(a&3) && field(a,off,out,4);
}
static uint32_t stock(CPU *c, uint32_t fn, uint32_t receiver, const uint32_t *arg) {
    CPU keep=*c; c->r[1]=receiver;
    uint32_t result=rt_invoke(c,fn,arg?1:0,arg);
    *c=keep;
    return result;
}
/* Use the same NPC base, face and override choice the stock setter uses.
 * Only run on the spilled and stack-checked retained menu owner. */
static bool parts(CPU *c, EceNoseTarget *t) {
    const uint32_t a=t->scope.actor, b=t->scope.base;
    if (stock(c,0x44D240,a,NULL)!=b || !(t->face=stock(c,0x731590,a,NULL))) return false;
    if ((uint8_t)stock(c,0x5681C0,b,NULL)) {
        t->list=stock(c,0x568280,0,&b); t->count=stock(c,0x5682F0,0,&b);
    } else {
        uint8_t count;
        if (!w32(b,0x14C,&t->list) || !field(b,0x150,&count,1)) return false;
        t->count=count;
    }
    return t->list && t->count && t->count<=ECE_HEAD_PART_LIMIT;
}
static bool same_frame(const SkyrimEceCommit *op) {
    return op && op->ticket==live.op.ticket && op->actor==live.op.actor && op->base==live.op.base &&
        op->movie==live.op.movie && op->table==live.op.table && op->count==live.op.count &&
        op->index==live.op.index && op->bits==live.op.bits;
}
static bool scope(CPU *c,uint32_t m) {
    return c && rt_current_cpu()==c && c==live.owner.cpu && m==live.owner.menu &&
        skyrim_ece_request_current(&live.owner,live.op.ticket);
}
static bool applied_field(uint32_t field, uint32_t index, uint32_t bits) {
    uint32_t actual, shown;
    return w32(live.morphs, 4 * field, &actual) &&
           w32(live.op.table + index * 0x134, 0x12C, &shown) && actual == bits && shown == bits;
}

static bool check_frame(CPU *c, uint32_t m, const SkyrimEceCommit *op) {
    SkyrimEceCommit actual={.ticket=live.op.ticket,.bits=live.op.bits};
    uint32_t root,morphs,shown,npc,race,race_id,sex;
    if (!same_frame(op) || !scope(c,m) || !skyrim_ece_menu_descriptors(read_guest,NULL,m,&actual) ||
        !same_frame(&actual) || !w32(actual.base,0xc4,&race) || !w32(race,0xc,&race_id) ||
        race_id!=live.claimed.player_race || !w32(m,0xf4,&sex) || sex!=(uint32_t)live.claimed.player_female || !w32(actual.movie,0x30,&root) || root!=live.movie_root ||
        !w32(m,skyrim_ece_race_rows(live.claimed.player_female),&shown) || shown!=live.rows || !w32(m,0xE4,&npc) || npc!=live.row_index ||
        !w32(actual.base,0x15C,&morphs) || morphs!=live.morphs) return false;
    if (!live.changed) return true;
    if (!live.face.fields) return applied_field(1, live.op.index, live.op.bits);
    for (unsigned i = 0; i < live.face.fields; ++i) {
        const SkyrimEceCommitField f = live.face.edit[i];
        if (!applied_field(f.field, f.index, f.bits)) return false;
    }
    return true;
}
static bool exact_names(uint32_t tri, const SkyrimEcePartInfo *i, EceNoseTarget *t) {
    uint32_t table,recs,count;
    char neg[sizeof("NoseDown")], pos[sizeof("NoseUp")];
    return i->nose_down>=0 && i->nose_up>=0 && i->nose_down<i->records && i->nose_up<i->records &&
        w32(tri,8,&table) && w32(table,8,&count) && count==i->records && w32(table,0,&recs) &&
        w32(recs,(unsigned)i->nose_down*36,&t->down) && w32(recs,(unsigned)i->nose_up*36,&t->up) &&
        read_guest(NULL,t->down,neg,sizeof neg) && !memcmp(neg,"NoseDown",sizeof neg) &&
        read_guest(NULL,t->up,pos,sizeof pos) && !memcmp(pos,"NoseUp",sizeof pos);
}
/* TESModel::modelName at HDPT+0x20 is the selected NIF path. The TRI
 * cache has its own independent path and authenticated file checks. */
static bool expected_head_model(uint32_t part, uint32_t head_id, bool female) {
    const char *expected = female ? "actors/character/character assets/femalehead.nif" :
                                    "actors/character/character assets/malehead.nif";
    if (head_id>>24) expected = female ? "actors/character/ygnord/femalehead.nif" :
                                          "actors/character/ygnord/malehead.nif";
    const size_t length = strlen(expected)+1;
    uint32_t form, kind, name;
    char actual[sizeof("actors/character/character assets/femalehead.nif")];
    if (!w32(part,0xc,&form) || form!=head_id || !w32(part,0x3c,&kind) || kind!=1 ||
        !w32(part,0x20,&name) || !read_guest(NULL,name,actual,length)) return false;
    for (size_t i=0; i<length; ++i) {
        char c = actual[i];
        if (c>='A' && c<='Z') c += 'a'-'A';
        if (c=='\\') c = '/';
        if (c!=expected[i]) return false;
    }
    return true;
}

static bool identify(CPU *c) {
    EceNoseTarget *t=&live.target;
    *t=(EceNoseTarget){.scope={live.owner.scope.profile_generation, live.owner.scope.menu_generation,
                                live.owner.menu, live.owner.actor, live.owner.base},.index=live.op.index};
    uint32_t race, race_id;
    if (!w32(live.owner.base, 0xc4, &race) || !w32(race, 0xc, &race_id) ||
        race_id != live.claimed.player_race || !ece_tri_stock_begin(c,read_guest,NULL)) return false;
    bool female = live.claimed.player_female;
    uint32_t head_id = skyrim_ece_race_head(race_id, female), vertices = female ? 996u : 898u;
    live.head_part = 0;
    bool okay=parts(c,t), matched=false, released=true;
    for (unsigned i=0;okay && i<t->count;++i) {
        uint32_t p,id,path;
        okay=w32(t->list,4*i,&p) && w32(p,0xC,&id);
        if (!okay || !head_id || id!=head_id) continue;
        if (matched || !expected_head_model(p,head_id,female) || !w32(p,0x7C,&path)) { okay=false; break; }
        uint32_t entry=ece_tri_stock_lookup(c,path,vertices), tri;
        SkyrimEcePartInfo data={0};
        matched=entry && w32(entry,0x2C,&tri) && skyrim_ece_tri_part_source(c,path,entry,tri,&data) &&
            data.vertices==vertices && data.records==(female ? 124u : 134u) && exact_names(tri,&data,t);
        if (entry) released=ece_tri_stock_release(c,entry);
        okay=matched && released;
        if (okay) live.head_part = p;
    }
    bool ended=ece_tri_stock_end(c);
    if (!released || (!ended && ece_tri_stock_active())) (void)ece_nose_edit_discard();
    return okay && ended && matched;
}
static bool active_target(void *ctx,EceNoseTarget *out) {
    CPU *c=ctx;
    uint32_t a,b,race,race_id,sex;
    if (!scope(c,live.owner.menu) || !skyrim_ece_menu_owner(read_guest,NULL,live.owner.menu,&a,&b) ||
        a!=live.owner.actor || b!=live.owner.base || !w32(b,0xc4,&race) ||
        !w32(race,0xc,&race_id) || race_id!=live.claimed.player_race ||
        !w32(live.owner.menu,0xf4,&sex) || sex!=(uint32_t)live.claimed.player_female ||
        !expected_head_model(live.head_part,skyrim_ece_race_head(race_id,sex!=0),sex!=0)) return false;
    *out=live.target;
    return parts(c,out) && out->face==live.target.face && out->list==live.target.list &&
        out->count==live.target.count;
}
static bool report(SkyrimEceReport r) {
    return skyrim_ece_request_report(&live.owner,live.op.ticket,r);
}
/* Report only a closed operation. Selection and the retained menu tick
 * may run concurrently; a later selection cannot supply this result. */
static void record_end(uint64_t ticket) {
    SkyrimEceView v=skyrim_ece_request_snapshot();
    SkyrimEceStatus s=v.serial==ticket ? v.status : SKYRIM_ECE_DROPPED;
    if (ece_nose_edit_must_discard() && s!=SKYRIM_ECE_CLEANUP_FAILED) s=SKYRIM_ECE_UNCONFIRMED;
    if (s>=SKYRIM_ECE_APPLIED && s<=SKYRIM_ECE_VERTEX_SAVED)
        fprintf(stderr,"IOS_ECE_EDIT schema=1 status=%u\n",(unsigned)s);
}
static bool verify_choice(const uint8_t *bytes, size_t size, SkyrimEceChoice *check) {
    if (!bytes || !launch.hash(bytes, size, check->digest) ||
        memcmp(check->digest, live.claimed.choice.digest, sizeof check->digest)) return false;
    EceSlotVertices vertices;
    bool parsed = ece_slot_vertices((const char *)bytes,size,&vertices) == ECE_VERTEX_OK;
    SkyrimEceReference reference = skyrim_ece_reference((const char *)bytes,size,parsed ? vertices.vertex_num : 0);
    if (!reference.stock_head || reference.stock_head != skyrim_ece_preset_head(live.claimed.player_race, live.claimed.player_female)) return false;
    if (reference.group != SKYRIM_ECE_REFERENCE_HUMAN &&
        !skyrim_ece_profile_slider_matches(launch.data_fd, reference.group, launch.hash)) return false;
    if (live.face.fields) {
        SkyrimEceFaceCommit fresh = {0};
        if (skyrim_ece_slot_face_preview((const char *)bytes, size, &check->face) != SKYRIM_ECE_SLOT_OK ||
            (check->draft_fields & ~check->face.present)) return false;
        for (unsigned i = 0; i < SKYRIM_ECE_STOCK_FIELDS; ++i) {
            if (check->draft_fields & (1u << i)) check->face.value[i] = live.claimed.choice.face.value[i];
        }
        return skyrim_ece_menu_face(read_guest, NULL, &live.op, &check->face, &fresh) &&
               live.face.fields == fresh.fields &&
               !memcmp(live.face.edit, fresh.edit, fresh.fields * sizeof *fresh.edit);
    }
    return skyrim_ece_slot_stock_nose_height((const char *)bytes, size, &check->nose_height) == SKYRIM_ECE_SLOT_OK &&
           !memcmp(&check->nose_height, &live.claimed.choice.nose_height, sizeof(float));
}

#include "mod_ece_live_vertex.h"
#include "mod_ece_world_vertex.h"
#include "mod_ece_named_runtime.h"

static bool dispatch(CPU *c) {
    uint8_t *bytes=NULL; size_t n=0;
    SkyrimEceChoice check=live.claimed.choice;
    const int err=check.kind==SKYRIM_ECE_IMPORTED ?
        skyrim_mod_read_ece_slot(launch.profile_fd,check.index,&bytes,&n) :
        skyrim_mod_read_ece_bundled(launch.data_fd,check.index,&bytes,&n);
    EceNoseRequest edit={0};
    EceNoseOwnerOps ops={.read=read_guest,.current=active_target,.writable=NULL};
    bool ok = !err && verify_choice(bytes, n, &check) && identify(c) &&
        (live.face.fields ? ece_stock_edit_prepare(&edit, &ops, c, &live.face)
                          : ece_nose_edit_prepare(&edit, &ops, c, (const char *)bytes, n));
    free(bytes);
    if (ok) {
        live.marker=skyrim_ece_trial_begin(launch.profile_fd);
        live.marked=live.marker>=0;
        ok=live.marked;
    }
    if (!ok || !skyrim_ece_request_dispatch(&live.owner,live.op.ticket,&check)) {
        if (live.marked && !ece_nose_edit_must_discard()) {
            if (!skyrim_ece_trial_finish(launch.profile_fd,live.marker)) (void)ece_nose_edit_discard();
            live.marked=false;
        }
        if (edit.pending) (void)ece_nose_edit_finish(&edit,false,c,&ops,c);
        (void)report(ece_nose_edit_must_discard()?SKYRIM_ECE_REPORT_CLEANUP_FAILED:SKYRIM_ECE_REPORT_REFUSED);
        return false;
    }
    EceNoseEditResult r=ece_nose_edit_finish(&edit,true,c,&ops,c);
    live.changed=r==ECE_EDIT_VERIFIED;
    if (live.changed) return report(SKYRIM_ECE_REPORT_GEOMETRY);
    bool cleanup_failed=false;
    if (r==ECE_EDIT_UNCHANGED || r==ECE_EDIT_REFUSED || r==ECE_EDIT_CANCELLED) {
        cleanup_failed=!skyrim_ece_trial_finish(launch.profile_fd,live.marker);
    } else cleanup_failed=close(live.marker)!=0;  /* keep the on-disk quarantine */
    live.marked=false;
    if (cleanup_failed) (void)ece_nose_edit_discard();
    (void)report(cleanup_failed?SKYRIM_ECE_REPORT_CLEANUP_FAILED:
                 r==ECE_EDIT_UNCHANGED?SKYRIM_ECE_REPORT_UNCHANGED:
                 r==ECE_EDIT_REFUSED || r==ECE_EDIT_CANCELLED?SKYRIM_ECE_REPORT_REFUSED:SKYRIM_ECE_REPORT_UNCONFIRMED);
    return false;
}
static bool finish_marker(void *unused) {
    (void)unused;
    if (!live.marked) return false;
    live.marked=false;
    return skyrim_ece_trial_finish(launch.profile_fd,live.marker);
}
static bool retained_tick(CPU *c, uint32_t m, SkyrimEceCommit *op, bool supports_face, bool supports_vertex) {
    SkyrimEceView v = skyrim_ece_request_snapshot();
    if (!v.enabled || memcmp(v.scope.profile, launch.profile, 16) || v.quarantined ||
        ece_nose_edit_must_discard()) return false;
    uint32_t a, b, race, race_id, sex;
    if (!skyrim_ece_menu_owner(read_guest, NULL, m, &a, &b) || !w32(m,0xf4,&sex) || sex>1 ||
        !w32(b,0xc4,&race) || !w32(race,0xc,&race_id) ||
        (skyrim_ece_ygnord(race_id) && !launch.ygnord)) {
        if (v.menu_open) skyrim_ece_request_reset_menu();
        return false;
    }
    if (!v.menu_open) {
        if (!skyrim_ece_request_open_race(&v.scope, c, m, a, b, supports_face, race_id, sex!=0, &live.owner)) return false;
        v=skyrim_ece_request_snapshot();
    } else if (live.owner.cpu != c || live.owner.menu != m || live.owner.actor != a ||
               live.owner.base != b || v.stock_face != supports_face || v.player_race != race_id || v.player_female != (sex!=0)) {
        skyrim_ece_request_reset_menu();
        return false;
    }
    observe_named_mode(c,v);
    VertexIdentity vi;
    const bool allow_vertex = supports_vertex && vertex_identity(a,b,&vi) && vi.race==race_id && vi.sex==sex;
    if (v.vertex_preview != allow_vertex) skyrim_ece_request_vertex_available(&live.owner,allow_vertex);
    if (!op || v.status != SKYRIM_ECE_CONFIRMED ||
        !skyrim_ece_request_claim(&live.owner, &live.claimed)) return false;

    live.op = (SkyrimEceCommit){.ticket = live.claimed.serial};
    live.face = (SkyrimEceFaceCommit){0};
    live.changed = false;
    const SkyrimEceChoice *choice = &live.claimed.choice;
    const bool face = choice->face.present != 0;
    if (!face) memcpy(&live.op.bits, &choice->nose_height, sizeof live.op.bits);
    if (!skyrim_ece_menu_descriptors(read_guest, NULL, m, &live.op) ||
        !w32(m, skyrim_ece_race_rows(sex!=0), &live.rows) || !w32(m, 0xE4, &live.row_index) ||
        !w32(live.op.movie, 0x30, &live.movie_root) || !w32(live.op.base, 0x15C, &live.morphs) ||
        (face && (!supports_face || !skyrim_ece_menu_face(read_guest, NULL, &live.op, &choice->face, &live.face)))) {
        (void)report(SKYRIM_ECE_REPORT_REFUSED);
        record_end(live.op.ticket);
        live.op.ticket = 0;
        return false;
    }
    if (supports_face) {
        live.face.anchor = live.op;
        *(SkyrimEceFaceCommit *)op = live.face;
    } else {
        *op = live.op;
    }
    return true;
}

static bool quest_restore(CPU *cpu) {
    SkyrimVmScope vm;
    uint32_t registry, stack, string_ref, movie, actor, base, race, base_race, name, race_id;
    uint8_t sex_flags, type;
    const uint32_t sp = cpu->r[4];
    if (!w32(sp, 4, &registry) || !w32(sp, 8, &stack) || !stack ||
        !w32(sp, 16, &string_ref) || !w32(string_ref, 0, &movie) ||
        movie < 0x10000 || movie >= GUEST_VA_END) return false;
    /* Ordinary movies bypass quest work. The complete localized name is
     * compared below, including commas in custom race names. */
    size_t room = GUEST_VA_END - movie;
    const char *message = (const char *)MEM + movie;
    size_t prefix = strnlen(message, room < 523 ? room : 523);
    if (!memchr(message, ',', prefix) || !skyrim_vm_scope_current(&vm) || vm.registry != registry ||
        !w32(0x1B2E8E4, 0, &actor) || !w32(actor, 0x24, &base) || !w32(base, 0xC, &race_id) || race_id != 7 ||
        !field(base, 0x12, &type, 1) || type != 0x2B || !field(base, 0x24, &sex_flags, 1) ||
        !w32(actor, 0x130, &race) || !w32(base, 0xC4, &base_race) || race != base_race ||
        !field(race, 0x12, &type, 1) || type != 0x0E || !w32(race, 0xC, &race_id) ||
        !w32(race, 0x18, &name) || name < 0x10000 || name >= GUEST_VA_END) return false;
    size_t name_room = GUEST_VA_END - name;
    const char *race_name = (const char *)MEM + name;
    size_t n = strnlen(race_name, name_room < 512 ? name_room : 512);
    if (!n || n == name_room || n >= 512 || prefix < n + 11 || memcmp(message + n, ",version,2,", 11)) return false;
    size_t limit = n + 1 + ECE_QUEST_FACE_LIMIT + 1;
    size_t length = strnlen(message, room < limit ? room : limit);
    return length != room && length < limit &&
           !memcmp(race_name, message, n) && skyrim_ece_quest_observe(&vm, race_id, sex_flags & 1u, message+n+1, length-n-1);
}

#ifdef SKYRIM_IOS_MOD_HOOKS
#include "mod_ece_body_game.h"
#include "mod_ece_camera_game.h"
#endif
#ifdef SKYRIM_IOS_ECE_HEAD_EXPORT
#include "mod_ece_head_export_game.h"
#endif
bool skyrim_ece_live_notify(CPU *c, enum SkyrimEceCommitEvent event, uint32_t m, SkyrimEceCommit *op) {
    if (!launch.enabled || !c || rt_current_cpu()!=c) return false;
    if (event == SkyrimEceCommitQuestRestore) return !m && !op && quest_restore(c);
#ifdef SKYRIM_IOS_ECE_HEAD_EXPORT
    if(event==SkyrimEceCommitTaskQueue && !m && !op) export_head_tick(c);
#endif
#ifdef SKYRIM_IOS_MOD_HOOKS
    if(event==SkyrimEceCommitTaskQueue && !m && !op) ece_camera_pump(c);
#endif
    if (event == SkyrimEceCommitTaskQueue && !m && !op) skyrim_ece_quest_pump_replay(c);
    if (event == SkyrimEceCommitTaskQueue && !m && !op && poll_vertex_save(c)) return true;
    if (event == SkyrimEceCommitTaskQueue && !m && !op && poll_named_save(c)) return true;
#ifdef SKYRIM_IOS_MOD_HOOKS
    if (event==SkyrimEceBodyBegin) return !op && body_begin(c,m);
    if (event==SkyrimEceBodyLocal) return body_local(c,m,(SkyrimEceLocalTransform *)op);
    if (event==SkyrimEceBodyEnd) { body_end(c,m); return true; }
    if (event == SkyrimEceCommitTaskQueue && !m && !op) {
        extern bool skse_ece_refresh_player_hair(CPU *);
        extern bool skse_ece_player_color(CPU *, uint32_t, bool);
        uint64_t owner;
        uint32_t rgb;
        if (skyrim_ece_next_hair_rgb(&owner, &rgb)) {
            if (!skse_ece_player_color(c, rgb, false)) {
                skyrim_ece_finish_hair_rgb(owner, false);
            } else if (skyrim_ece_quest_edit_hair(c, rgb)) {
                SkyrimEceView view = skyrim_ece_request_snapshot();
                bool valid = view.enabled && !view.quarantined && view.scope.profile_generation == owner;
                if (!valid) skyrim_ece_finish_hair_rgb(owner, false);
                else if (skse_ece_player_color(c, rgb, true) && skse_ece_refresh_player_hair(c))
                    skyrim_ece_finish_hair_rgb(owner, true);
            }
        }
        body_edit(c);
        return skse_ece_refresh_player_hair(c);
    }
#endif
    if (event==SkyrimEceFodBuilt || event==SkyrimEceFodRetiring) {
        observe_fod((const SkyrimEceFodEvent *)op,event==SkyrimEceFodBuilt);
        return true;
    }
    if (event==SkyrimEcePlayerScene) {
        bool sculpt=world_vertices(c,m,(const SkyrimEceVertexCommit *)op);
        return world_named(c,m,(const SkyrimEceVertexCommit *)op) || sculpt;
    }
    if (event == SkyrimEceCommitSupportsVertex) return op == NULL;
    if (event == SkyrimEceCommitSupportsFace) return op == NULL;
    if (event==SkyrimEceCommitReset) {
        cancel_vertex_save();
        cancel_named_save(false);
        skyrim_ece_request_reset_menu();
        if (live.changed) (void)ece_nose_edit_discard();
        if (live.marked && !live.busy) { close(live.marker); live.marked=false; }
        memset(&live.owner,0,sizeof live.owner);
        return false;
    }
    if (live.busy) return false;
    if (event == SkyrimEceCommitTick || event == SkyrimEceCommitTickFace || event == SkyrimEceCommitTickVertex)
        return retained_tick(c, m, op,event != SkyrimEceCommitTick,event == SkyrimEceCommitTickVertex);
    if (!op || !op->ticket || op->ticket!=live.op.ticket) return false;
    bool ok=false;
    if (event!=SkyrimEceCommitFailed && check_frame(c,m,op)) {
        live.busy=true;
        switch (event) {
            case SkyrimEceCommitVertexRequested: ok=live.claimed.choice.preview_vertices; break;
            case SkyrimEceCommitVertex:
                ok=live.claimed.choice.preview_vertices && preview_vertices(c,(SkyrimEceVertexCommit *)op);
                record_end(live.op.ticket);
                live.op.ticket=0;
                break;
            case SkyrimEceCommitDispatch: ok=!live.claimed.choice.preview_vertices && !live.marked && !live.changed && dispatch(c); break;
            case SkyrimEceCommitCurrent: ok=true; break;
            case SkyrimEceCommitUI: ok=report(SKYRIM_ECE_REPORT_UI_REFRESH); break;
            case SkyrimEceCommitMark: ok=report(SKYRIM_ECE_REPORT_MARK_ACCEPTED); break;
            case SkyrimEceCommitActor: ok=report(SKYRIM_ECE_REPORT_ACTOR_REFRESH); break;
            case SkyrimEceCommitEnd:
                ok=skyrim_ece_request_finish(&live.owner,live.op.ticket,finish_marker,NULL);
                break;
            default: break;
        }
        live.busy=false;
    }
    if (!ok && live.changed) { (void)ece_nose_edit_discard(); (void)report(SKYRIM_ECE_REPORT_UNCONFIRMED); }
    bool refused_dispatch=event==SkyrimEceCommitDispatch && !ok;
    if ((event==SkyrimEceCommitFailed || refused_dispatch) && !live.changed) (void)report(SKYRIM_ECE_REPORT_REFUSED);
    if (event==SkyrimEceCommitEnd || event==SkyrimEceCommitFailed || refused_dispatch) {
        record_end(live.op.ticket);
        if (live.marked) { close(live.marker); live.marked=false; }
        live.op.ticket=0; live.changed=false;
    }
    return ok;
}
