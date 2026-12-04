/* Immutable source bank; first used only by the opt-in editor or a saved
 * ECE quest containing a named morph. Retain just the two original dense
 * records for each verified pair, not seven complete TRI/INI files. */
#include "mod_ece_named_parts.h"
static pthread_mutex_t bank_lock=PTHREAD_MUTEX_INITIALIZER;
typedef struct {
    bool checked,ready;
    unsigned group;
    uint8_t sides[ECE_NAMED_COUNT];
    void *storage;
    EceNamedPair pairs[ECE_NAMED_COUNT];
} NamedBank;
static NamedBank banks[3][2];
static NamedBank *named_bank(uint32_t race,unsigned sex) {
    if (sex>1 || !skyrim_ece_race_head(race,sex!=0)) return NULL;
    SkyrimEceReferenceGroup group;
    switch (race) {
    case 0x13742: case 0x8883d: case 0x13743: case 0x88840: case 0x13749: case 0x88884:
        group=SKYRIM_ECE_REFERENCE_ELF; break;
    case 0x13747: case 0xa82b9: group=SKYRIM_ECE_REFERENCE_ORC; break;
    default: group=SKYRIM_ECE_REFERENCE_HUMAN; break;
    }
    NamedBank *bank=&banks[group-SKYRIM_ECE_REFERENCE_HUMAN][sex];
    pthread_mutex_lock(&bank_lock);
    if (!bank->checked && launch.enabled) {
        bank->checked=true; bank->group=group;
        SkyrimEcePart head=sex?SKYRIM_ECE_PART_HEAD:SKYRIM_ECE_PART_MALE_HEAD;
        if (skyrim_ece_named_part(group,sex!=0,head,launch.data_fd,launch.hash,bank->pairs,&bank->storage)) {
            for (unsigned i=0;i<ECE_NAMED_COUNT;++i) {
                EceNamedPair *p=&bank->pairs[i];
                bank->sides[i]=p->known_sides & skyrim_ece_named_sides(group,sex!=0,p->id);
                if (bank->sides[i]) bank->ready=true;
            }
        }
    }
    bool ready=bank->ready;
    pthread_mutex_unlock(&bank_lock);
    return ready?bank:NULL;
}

static bool named_menu(SkyrimEceView v) {
    return v.enabled && v.menu_open && !v.quarantined && skyrim_ece_race_head(v.player_race,v.player_female);
}
/* Only the retained character-creation tick reads Scaleform. UIKit gets an
 * immutable answer for the same menu generation. A missing property can be
 * transient while the original panel loads. */
extern int skse_ece_quest_menu_mode(CPU *);
static _Atomic uint64_t named_full_menu;
static void observe_named_mode(CPU *cpu,SkyrimEceView v) {
    static _Thread_local uint64_t last_generation;
    static _Thread_local unsigned retry;
    if(launch.named_scale!=2 || !v.menu_open || !v.scope.menu_generation) return;
    if(last_generation!=v.scope.menu_generation) {
        last_generation=v.scope.menu_generation;
        retry=0;
    }
    if(retry) { --retry; return; }
    int mode=skse_ece_quest_menu_mode(cpu);
    atomic_store(&named_full_menu,mode==2 ? v.scope.menu_generation : 0);
    retry=mode?59:9;
}
static unsigned named_range(SkyrimEceView v) {
    return launch.named_scale==2 && v.menu_open && v.scope.menu_generation &&
        atomic_load(&named_full_menu)==v.scope.menu_generation ? 2u : 1u;
}
bool skyrim_ece_named_list(uint32_t race,unsigned sex,SkyrimEceNamedControls *out) {
    SkyrimEceView v=skyrim_ece_request_snapshot();
    SkyrimVmScope vm;
    if (!out || race!=v.player_race || sex!=v.player_female || !named_menu(v) || !skyrim_vm_scope_current(&vm))
        return false;
    NamedBank *bank=named_bank(race,sex);
    if (!bank) return false;
    EceNamedSliders values={0};
    uint64_t revision;
    (void)skyrim_ece_quest_named_current(race,sex,&revision,&values);
    unsigned factor=values.limited ? 1 : named_range(v);
    out->limit=(int)factor*100;
    out->step=factor==2 && launch.named_step==2 ? 5 : 10;
    for (unsigned i=0;i<ECE_NAMED_COUNT;++i) {
        out->rows[i]=(SkyrimEceNamedControl){.id=bank->pairs[i].id,
            .hundredths=(int)lroundf(100.f*values.value[i]),.sides=bank->sides[i],
            .recorded=values.state[i]==1,.editable=values.state[i]!=2 && fabsf(values.value[i])<=factor && bank->sides[i]!=0 &&
                (!values.value[i] || (bank->sides[i]&(values.value[i]<0 ? 1u : 2u)))};
        memcpy(out->rows[i].label,bank->pairs[i].label,sizeof out->rows[i].label);
    }
    return true;
}
typedef struct {
    SkyrimVmScope vm;
    SkyrimEceScope scope;
    uint64_t ticket,deadline;
    unsigned id,attempts;
    uint32_t race;
    bool female;
    int value;
} NamedSave;
static pthread_mutex_t named_lock=PTHREAD_MUTEX_INITIALIZER;
static _Atomic SkyrimEceNamedStatus named_status;
static NamedSave named_save;
static uint64_t next_named;
SkyrimEceNamedStatus skyrim_ece_named_status(void) {return atomic_load(&named_status);}

bool skyrim_ece_named_request(const SkyrimEceView *seen,unsigned id,int hundredths) {
    int i=ece_named_index(id);
    SkyrimEceView v=skyrim_ece_request_snapshot();
    SkyrimVmScope vm;
    uint64_t now=vertex_clock();
    int limit=(int)named_range(v)*100;
    if (!seen || i<0 || hundredths>limit || hundredths< -limit || !named_menu(v) ||
        !named_menu(*seen) || !now || seen->scope.profile_generation!=v.scope.profile_generation ||
        seen->scope.menu_generation!=v.scope.menu_generation || seen->player_race!=v.player_race || seen->player_female!=v.player_female || !skyrim_vm_scope_current(&vm))
        return false;
    NamedBank *bank=named_bank(v.player_race,v.player_female);
    if (!bank || !bank->sides[i] || (hundredths && !(bank->sides[i] & (hundredths<0 ? 1u : 2u)))) return false;
    EceNamedSliders current={0};
    uint64_t revision;
    if (skyrim_ece_quest_named_current(v.player_race,v.player_female,&revision,&current) &&
        (current.state[i]==2 || fabsf(current.value[i])*100.f > (float)limit+0.0001f ||
         (current.limited && (hundredths>100 || hundredths< -100)))) return false;
    pthread_mutex_lock(&named_lock);
    bool available=next_named<UINT64_MAX && atomic_load(&named_status)!=SKYRIM_ECE_NAMED_QUEUED;
    if (available) {
        named_save=(NamedSave){vm,v.scope,++next_named,now+UINT64_C(25000000000),id,0,v.player_race,v.player_female,hundredths};
        atomic_store(&named_status,SKYRIM_ECE_NAMED_QUEUED);
    }
    pthread_mutex_unlock(&named_lock);
    return available;
}
static void cancel_named_save(bool retire) {
    pthread_mutex_lock(&named_lock);
    bool queued=atomic_load(&named_status)==SKYRIM_ECE_NAMED_QUEUED;
    bool attempted=queued && named_save.attempts;
    if (queued || retire) {
        named_save.ticket=0;
        atomic_store(&named_status,queued ? SKYRIM_ECE_NAMED_REFUSED : SKYRIM_ECE_NAMED_IDLE);
    }
    pthread_mutex_unlock(&named_lock);
    if (attempted) skyrim_ece_quest_cancel_edit();
}
extern bool skyrim_ece_quest_edit_named(CPU *,unsigned,int);
static bool poll_named_save(CPU *cpu) {
    if (atomic_load(&named_status)!=SKYRIM_ECE_NAMED_QUEUED) return false;
    pthread_mutex_lock(&named_lock);
    NamedSave request=named_save;
    if (request.ticket) ++named_save.attempts;
    pthread_mutex_unlock(&named_lock);
    if (!request.ticket) return false;
    SkyrimEceView v=skyrim_ece_request_snapshot();
    SkyrimVmScope vm;
    uint32_t p,b;
    uint64_t now=vertex_clock();
    VertexIdentity identity;
    bool valid=named_menu(v) && now && now<request.deadline && request.attempts<1800 &&
        v.scope.profile_generation==request.scope.profile_generation && v.scope.menu_generation==request.scope.menu_generation &&
        skyrim_vm_scope_current(&vm) && vm.epoch==request.vm.epoch && vm.registry==request.vm.registry &&
        w32(0x1B2E8E4,0,&p) && w32(p,0x24,&b) && vertex_identity(p,b,&identity) &&
        identity.race==request.race && identity.sex==request.female && v.player_race==request.race && v.player_female==request.female;
    bool wide=valid && named_range(v)==2 && skse_ece_quest_menu_mode(cpu)==2;
    if(request.value>100 || request.value< -100) valid=valid && wide;
    bool saved=valid && (wide ? skyrim_ece_quest_edit_named_scaled(cpu,request.id,request.value) :
                                 skyrim_ece_quest_edit_named(cpu,request.id,request.value));
    if (!valid || saved) {
        pthread_mutex_lock(&named_lock);
        bool same=named_save.ticket==request.ticket && atomic_load(&named_status)==SKYRIM_ECE_NAMED_QUEUED;
        if (same) atomic_store(&named_status,saved?SKYRIM_ECE_NAMED_SAVED:SKYRIM_ECE_NAMED_REFUSED);
        pthread_mutex_unlock(&named_lock);
        if (same && !valid && request.attempts) skyrim_ece_quest_cancel_edit();
    }
    return true;
}

/* At most one source record is submitted per stock player-scene update.
 * The coordinates from a previous confirmed update allow subtraction only
 * while exactly that result is still present in the same FOD. */
static atomic_flag named_rendering=ATOMIC_FLAG_INIT;
static struct {
    uint64_t last_head,last_revision;
    uint32_t last_root,last_face;
    unsigned skip;
} named_shape;
typedef struct {
    uint32_t actor,base,root,face;
    uint64_t revision;
    VertexIdentity identity;
    NamedBank *bank;
    EceNamedSliders wanted;
    bool displayed[ECE_NAMED_COUNT];
    bool done;
} NamedWorld;

static bool named_current(CPU *cpu,const NamedWorld *w) {
    uint32_t actor,base,face;
    VertexIdentity identity;
    return rt_current_cpu()==cpu && w32(0x1B2E8E4,0,&actor) && actor==w->actor &&
        w32(actor,0x24,&base) && base==w->base && vertex_identity(actor,base,&identity) &&
        identity.race==w->identity.race && identity.sex==w->identity.sex &&
        cached_world_face(actor,w->root,&face) && face==w->face &&
        skyrim_ece_quest_named_revision_hint()==w->revision;
}
#include "mod_ece_named_scene.h"

static void acknowledge_named(const NamedWorld *w) {
    if (atomic_load(&named_status)!=SKYRIM_ECE_NAMED_SAVED) return;
    SkyrimVmScope vm;
    if (!skyrim_vm_scope_current(&vm)) return;
    pthread_mutex_lock(&named_lock);
    int i=ece_named_index(named_save.id);
    if (atomic_load(&named_status)==SKYRIM_ECE_NAMED_SAVED && i>=0 && w->displayed[i] && vm.epoch==named_save.vm.epoch &&
        vm.registry==named_save.vm.registry && w->identity.race==named_save.race && w->identity.sex==named_save.female && w->wanted.state[i]==1 &&
        fabsf(w->wanted.value[i]-(float)named_save.value/100.f)<0.000001f)
        atomic_store(&named_status,SKYRIM_ECE_NAMED_APPLIED);
    pthread_mutex_unlock(&named_lock);
}
static bool world_named(CPU *cpu,uint32_t root,const SkyrimEceVertexCommit *op) {
    const uint64_t revision=skyrim_ece_quest_named_revision_hint(),newest=atomic_load(&observed_heads);
    if (!revision || !newest || !op || !op->apply || live.busy || ece_nose_edit_must_discard() ||
        atomic_flag_test_and_set(&named_rendering)) return false;
    NamedWorld w={.actor=op->anchor.actor};
    uint32_t actor,loaded;
    bool applied=false;
    if (!w32(0x1B2E8E4,0,&actor) || actor!=w.actor || !w32(actor,0x24,&w.base) || !vertex_identity(actor,w.base,&w.identity) ||
        !w32(actor,0x44,&loaded) || !w32(loaded,0x20,&w.root) || !w.root || (root && root!=w.root) ||
        !cached_world_face(actor,w.root,&w.face)) goto done;
    if (named_shape.last_head==newest && named_shape.last_revision==revision &&
        named_shape.last_root==w.root && named_shape.last_face==w.face && named_shape.skip &&
        !(named_shape.skip==UINT_MAX && atomic_load(&named_status)==SKYRIM_ECE_NAMED_SAVED)) {
        if (named_shape.skip!=UINT_MAX) --named_shape.skip;
        goto done;
    }
    named_shape.last_head=newest; named_shape.last_revision=revision;
    named_shape.last_root=w.root; named_shape.last_face=w.face;
    named_shape.skip=29;
    if (!skyrim_ece_quest_named_current(w.identity.race,w.identity.sex,&w.revision,&w.wanted) ||
        w.revision!=revision || !(w.bank=named_bank(w.identity.race,w.identity.sex))) goto done;
    unsigned limit=w.wanted.limited ? 1 : launch.named_scale;
    for(unsigned i=0;i<ECE_NAMED_COUNT;++i)
        if(w.wanted.state[i]==1 && fabsf(w.wanted.value[i])>limit) w.wanted.state[i]=2;
    SkyrimEceVertexResult result=named_scene(cpu,&w,op);
    if (result==SKYRIM_ECE_VERTEX_VERIFIED) {
        named_shape.skip=0;
        applied=true;
    } else if (w.done && named_current(cpu,&w)) {
        acknowledge_named(&w);
        named_shape.skip=atomic_load(&named_status)==SKYRIM_ECE_NAMED_SAVED ? 29 : UINT_MAX;
    } else if (result==SKYRIM_ECE_VERTEX_UNCERTAIN) (void)ece_nose_edit_discard();
done:
    atomic_flag_clear(&named_rendering);
    return applied;
}
