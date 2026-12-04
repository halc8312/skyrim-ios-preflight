/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_body.h"
#include "mod_ece_body_config.h"
#include "classic_mod_layout.h"
#include <stdio.h>
#include <strings.h>
#include "mod_ece_body_pose.h"
#include "mobile_core.h"

static pthread_mutex_t body_lock=PTHREAD_MUTEX_INITIALIZER;
static SkyrimEceBodyView published_body;
static uint16_t recent_bones;
static struct {
    const EceBodyConfig *config;
    EceBits available, recent;
    int values[ECE_FIELD_MAX];
} published_extra;
static struct {
    SkyrimEceBodyView seen;
    unsigned id;
    int value;
    uint64_t until, next_attempt;
    bool durable;
} body_request;
static atomic_bool body_pending;
static atomic_int body_status;

static bool body_same(SkyrimEceBodyView a, SkyrimEceBodyView b) {
    return a.generation && a.generation==b.generation && a.actor==b.actor && a.root==b.root &&
           a.race==b.race && a.sex==b.sex;
}
static void body_complete(int result) {
    atomic_store(&body_status,result);
    body_request.id=0;
    atomic_store(&body_pending,false);
}

SkyrimEceBodyView skyrim_ece_body_view(void) {
    SkyrimEceView state=skyrim_ece_request_snapshot();
    pthread_mutex_lock(&body_lock);
    SkyrimEceBodyView v=published_body;
    pthread_mutex_unlock(&body_lock);
    if (!state.enabled || state.quarantined || state.scope.profile_generation!=v.generation)
        return (SkyrimEceBodyView){0};
    return v;
}
/* All references are to immutable launch configuration and copied values. */
static int body_option_locked(unsigned id) {
    const EceBodyConfig *c=published_extra.config;
    for (unsigned i=0;c && i<c->fields;++i)
        if (c->field[i].id==id && ece_bit(published_extra.available,i)) return (int)i;
    return -1;
}
bool skyrim_ece_body_option(SkyrimEceBodyView v,unsigned index,unsigned *id,const char **label,unsigned *group) {
    if (!id || !label || !group) return false;
    pthread_mutex_lock(&body_lock);
    const EceBodyConfig *c=published_extra.config;
    bool ok=c && index<c->fields && body_same(v,published_body) && ece_bit(published_extra.available,index);
    if(ok) {
        *id=c->field[index].id; *label=c->field[index].label; *group=c->field[index].group;
    }
    pthread_mutex_unlock(&body_lock);return ok;
}
bool skyrim_ece_body_value(SkyrimEceBodyView seen,unsigned id,int *value) {
    if (!value) return false;
    pthread_mutex_lock(&body_lock);
    int option=body_option_locked(id);
    bool standard=id>=902 && id<=915 && (published_body.supported & (1u<<(id-902)));
    bool ok=body_same(seen,published_body) && (option>=0 || standard);
    if(ok) *value=option>=0? published_extra.values[option]:published_body.values[id-902];
    pthread_mutex_unlock(&body_lock);return ok;
}
bool skyrim_ece_body_range(SkyrimEceBodyView seen,unsigned id,int *minimum,int *maximum) {
    if(!minimum || !maximum || !ece_body_limit(id)) return false;
    pthread_mutex_lock(&body_lock);
    int option=body_option_locked(id);
    bool standard=id>=902 && id<=915 && (published_body.supported &(1u<<(id-902)));
    bool ok=body_same(seen,published_body) && (option>=0 || standard);
    if(ok && option>=0) {
        const EceBodyField *f=&published_extra.config->field[option];
        *minimum=f->minimum;*maximum=f->maximum;
    } else if(ok) {
        int limit=ece_body_limit(id)*(int)skyrim_ece_shortcut_slider_scale();
        *maximum=limit;
        *minimum=id==903 || limit<100 ? -limit:-99;
    }
    pthread_mutex_unlock(&body_lock);
    return ok;
}
bool skyrim_ece_body_request(SkyrimEceBodyView seen, unsigned id, int hundredths) {
    int minimum,maximum;
    if (!skyrim_ece_body_range(seen,id,&minimum,&maximum) || hundredths<minimum || hundredths>maximum || skyrim_ece_shortcut_entry()!=SKYRIM_ECE_ENTRY_JOURNAL)
        return false;
    uint16_t bit=id>=902 && id<=915 ? (uint16_t)(1u<<(id-902)) : 0;
    SkyrimEceBodyView now=skyrim_ece_body_view();
    pthread_mutex_lock(&body_lock);
    bool accepted=!body_request.id && body_same(now,seen) && body_same(seen,published_body) &&
                  ((seen.supported & now.supported & published_body.supported & bit) || body_option_locked(id)>=0);
    if (accepted) {
        body_request.seen=seen; body_request.id=id; body_request.value=hundredths;
        body_request.until=skyrim_mobile_now()+UINT64_C(25000000000);
        body_request.next_attempt=0; atomic_store(&body_status,0); body_request.durable=false;
        atomic_store(&body_pending,true);
    }
    pthread_mutex_unlock(&body_lock);
    return accepted;
}
int skyrim_ece_body_result(void) {
    if (atomic_load(&body_pending)) {
        SkyrimEceView view=skyrim_ece_request_snapshot();
        pthread_mutex_lock(&body_lock);
        if (body_request.id && (skyrim_mobile_now()>=body_request.until || !view.enabled ||
            view.quarantined || view.scope.profile_generation!=body_request.seen.generation))
            body_complete(-1);
        pthread_mutex_unlock(&body_lock);
    }
    return atomic_exchange(&body_status,0);
}
static _Thread_local struct {
    bool live;
    CPU *cpu;
    SkyrimEceBodyView view;
    uint32_t seen, prior_joints;
    const EceBodyConfig *config;
    EceBits known, visited, can_apply, pose_known, last_visited;
    bool extra_changed;
    EceConfiguredBone configured_pose[ECE_BONE_MAX];
    EceBodySliders sliders;
    EceBodyPose pose;
    uint64_t checked_hint;
    unsigned skip;
} body_scene;

static unsigned body_group(uint32_t race) {
    if (race==0x13740 || race==0x8883a || race==0x13745 || race==0x88845) return SKYRIM_ECE_BODY_BEAST;
    if (launch.ygnord && skyrim_ece_ygnord(race)) {
        uint32_t handler,file; uint8_t index;
        unsigned i=race>>24;
        char filename[sizeof "EnhancedCharacterEdit.esp"];
        if (w32(CLASSIC_DATA_HANDLER,0,&handler) && w32(handler,CLASSIC_LOADED_MODS+4*i,&file) &&
            field(file,CLASSIC_FILE_INDEX,&index,1) && index==i &&
            field(file,CLASSIC_FILE_NAME,filename,sizeof filename) && filename[sizeof filename-1]==0 &&
            !strcasecmp(filename,"EnhancedCharacterEdit.esp")) return SKYRIM_ECE_REFERENCE_HUMAN;
    }
    switch (skyrim_ece_race_head(race,false)) {
        case 0x51630: case 0x51633: case 0x5162f: case 0x5162e: return SKYRIM_ECE_REFERENCE_HUMAN;
        case 0x5162c: case 0x5162d: case 0x5162b: return SKYRIM_ECE_REFERENCE_ELF;
        case 0x5162a: return SKYRIM_ECE_REFERENCE_ORC;
        default: return SKYRIM_ECE_REFERENCE_UNKNOWN;
    }
}
/* ECE assigns a default table to unlisted races by head CharGen TRI. The
 * two beast pairs below have their own CharGen paths in the LE master; they
 * select the limited skeleton table even with More Body Slider installed. */
static bool beast_body_model(uint32_t npc,uint32_t race,bool female) {
    bool cat=race==0x13745 || race==0x88845;
    uint32_t expected=cat ? (female?0x51612u:0x51616u) : (female?0x51613u:0x51614u);
    const char *name=cat ? (female?"femaleheadkhajiitchargen.tri":"maleheadkhajiitchargen.tri") :
                           (female?"femaleheadargonianchargen.tri":"maleheadargonianchargen.tri");
    char path[92];
    snprintf(path,sizeof path,"actors/character/character assets/%s",name);
    uint32_t parts;uint8_t count;
    if(!w32(npc,0x14c,&parts) || !field(npc,0x150,&count,1) || count>96) return false;
    bool found=false;
    for (unsigned i=0;i<count;++i) {
        uint32_t part,id,type,tri;
        if (!w32(parts,4*i,&part) || !w32(part,0x3c,&type)) return false;
        if(type!=1) continue;
        if(found || !w32(part,0xc,&id) || id!=expected || !w32(part,0x7c,&tri)) return false;
        char actual[sizeof path];
        size_t length=strlen(path)+1;
        if(!field(tri,0,actual,length)) return false;
        for(size_t j=0;j<length;++j) {
            unsigned char c=(unsigned char)actual[j];
            if ((c=='\\' ? '/' : tolower(c))!=path[j]) return false;
        }
        found=true;
    }
    return found;
}
static bool body_identity(uint32_t player,SkyrimEceBodyView *v) {
    uint32_t current,base,loaded,race,npc_race,id;
    uint8_t sex,type;
    if (!w32(0x1b2e8e4,0,&current) || current!=player ||
        !field(player,0x12,&type,1) || type!=0x3e || !w32(player,0xc,&id) || id!=0x14 ||
        !w32(player,0x24,&base) || !field(base,0x12,&type,1) || type!=0x2b || !w32(base,0xc,&id) || id!=7 ||
        !w32(player,0x44,&loaded) || !w32(loaded,0x20,&v->root) || !v->root ||
        !field(base,0x24,&sex,1) || !w32(player,0x130,&race) || !w32(base,0xc4,&npc_race) || npc_race!=race ||
        !field(race,0x12,&type,1) || type!=0x0e || !w32(race,0xc,&v->race) ||
        !(launch.body_groups & (1u<<body_group(v->race)))) return false;
    if (body_group(v->race)==SKYRIM_ECE_BODY_BEAST && !beast_body_model(base,v->race,(sex&1)!=0)) return false;
    SkyrimEceView scope=skyrim_ece_request_snapshot();
    v->actor=player; v->sex=sex&1; v->generation=scope.scope.profile_generation;
    return scope.enabled && !scope.quarantined && v->generation;
}
static bool body_begin(CPU *c,uint32_t player) {
    if (body_scene.live || !launch.body_groups) return false;
    uint64_t hint=skyrim_ece_quest_body_revision_hint();
    /* A read-only discovery scan is sufficient occasionally until there
     * is a saved edit. A pending edit always rechecks the live owner. */
    if(body_scene.view.actor==player && !atomic_load(&body_pending) && !body_scene.sliders.present &&
       !body_scene.sliders.extra.count && hint==body_scene.checked_hint && body_scene.skip) {
        --body_scene.skip;
        return false;
    }
    SkyrimEceBodyView v={0};
    if (!body_identity(player,&v)) return false;
    bool same=body_same(body_scene.view,v);
    if (!same) {body_scene.prior_joints=0;body_scene.known=(EceBits){0};}
    body_scene.visited=(EceBits){0};
    body_scene.config=launch.body_config[body_group(v.race)];
    if(!same || hint!=body_scene.checked_hint) {
        memset(&body_scene.sliders,0,sizeof body_scene.sliders);
        uint64_t revision;
        if(hint) skyrim_ece_quest_body_current(v.race,v.sex,&revision,&body_scene.sliders);
    }
    bool changed=!same || hint!=body_scene.checked_hint ||
        memcmp(&body_scene.pose_known,&body_scene.known,sizeof(EceBits));
    body_scene.checked_hint=hint;
    body_scene.view=v; body_scene.live=true; body_scene.cpu=c; body_scene.seen=0;
    body_scene.skip=90;
    body_scene.extra_changed=changed;
    if (body_scene.config) {
        if (!changed) return true;
        body_scene.pose_known=body_scene.known;
        ece_body_config_pose(body_scene.config,&body_scene.sliders,body_scene.known,v.sex,
                             &body_scene.can_apply,body_scene.configured_pose);
    } else ece_body_pose_scaled(&body_scene.pose,&body_scene.sliders,body_scene.prior_joints,v.sex!=0,skyrim_ece_shortcut_slider_scale());
    return true;
}
static bool body_local(CPU *c,uint32_t node,SkyrimEceLocalTransform *t) {
    if (!body_scene.live || body_scene.cpu!=c || !t) return false;
    uint32_t name,p=node;
    if (t->anchor.table) {
        /* Stock BSFlattenedBoneTree can keep an uninstantiated bone as
         * a 0x78-byte record. No NiNode is allocated to access it. */
        p=t->anchor.table;
        uint32_t records,count,existing,vtable;
        if (!w32(p,0,&vtable) || vtable!=0x11186a4 || !w32(p,0xc0,&records) ||
            !w32(p,0xb8,&count) || count>8192 || node<records || (node-records)%0x78 ||
            (node-records)/0x78>=count || !w32(node,0x70,&existing) || existing ||
            !w32(node,0x74,&name)) return false;
    } else if (!w32(node,8,&name)) return false;
    if (name<0x10000 || name>=GUEST_VA_END-ECE_NAME_BYTES) return false;
    const char *s=(const char *)MEM+name;
    unsigned j=0;
    if(body_scene.config) {
        if(!memchr(s,0,ECE_NAME_BYTES)) return false;
        int found=ece_bone_lookup(body_scene.config,s);
        if(found<0) return false;
        j=(unsigned)found;
    } else {
        for(;j<JointCount;++j)
            if (*s==*ece_joint_names[j] && !strncmp(s,ece_joint_names[j],24)) break;
        if(j==JointCount) return false;
    }
    /* Traversal can recurse into another actor or an attachment in the same
     * thread. Verify ancestry while the caller owns the scene update lock. */
    for (unsigned depth=0;p!=body_scene.view.root;++depth) {
        if (depth==48 || !w32(p,0x18,&p) || !p) return false;
    }
    if(body_scene.config) {
        ece_set_bit(&body_scene.visited,j);
        const EceConfiguredBone *a=&body_scene.configured_pose[j];
        if(a->size && (!isfinite(a->scale) || a->scale<=0)) return false;
        if(a->pos && (!isfinite(a->xyz[0]) || !isfinite(a->xyz[1]) || !isfinite(a->xyz[2]))) return false;
        if(a->size) t->scale=a->scale;
        if(a->pos) memcpy(t->xyz,a->xyz,sizeof a->xyz);
        return a->size || a->pos;
    }
    body_scene.seen |= 1u<<j;
    EceJointAdjustment a=body_scene.pose.joint[j];
    if (!a.set_scale && !a.set_position) return false;
    /* ECE 1.59 multiplies scale contributions in its per-name map, then
     * writes the final value at +50. Its position map writes final XYZ
     * at +44/+48/+4c. Applying either on top of the previous local value
     * would double-count a scaled skeleton or the object's rest pose. */
    if (a.set_scale) t->scale=a.scale;
    if (a.set_position) { t->xyz[0]=0; t->xyz[1]=a.y; t->xyz[2]=a.z; }
    return true;
}
static void body_end(CPU *c,uint32_t actor) {
    if (!body_scene.live || body_scene.cpu!=c || body_scene.view.actor!=actor) return;
    body_scene.live=false;
    SkyrimEceBodyView v=body_scene.view;
    uint16_t available_before=ece_body_supported(body_scene.prior_joints,v.sex!=0);
    body_scene.prior_joints |= body_scene.seen;
    v.supported=ece_body_supported(body_scene.prior_joints,v.sex!=0) & ~body_scene.sliders.unsupported;
    for (unsigned i=0;i<ECE_BODY_SLOTS;++i) v.values[i]=(int)lroundf(100.f*body_scene.sliders.delta[i]);
    const EceBodyConfig *config=body_scene.config;
    if (config && !body_scene.extra_changed && !atomic_load(&body_pending) &&
        !memcmp(&body_scene.visited,&body_scene.last_visited,sizeof(EceBits))) return;
    body_scene.last_visited=body_scene.visited;
    pthread_mutex_lock(&body_lock);
    v.options=config?config->fields:0;
    published_extra.config=config;
    published_extra.available=(EceBits){0};
    published_extra.recent=(EceBits){0};
    if(config) {
        for(unsigned w=0;w<ECE_BONE_MAX/64;++w) body_scene.known.word[w]|=body_scene.visited.word[w];
        for(unsigned f=0;f<config->fields;++f) {
            const EceBodyField *def=&config->field[f];
            if(!(def->sex_mask & (1u<<v.sex)) || !ece_bits_cover(body_scene.known,def->required)) continue;
            bool ambiguous=false; float d=0;
            bool has=ece_body_delta(&body_scene.sliders,def->id,&d,&ambiguous);
            if(ambiguous || d<(float)def->minimum/100.f || d>(float)def->maximum/100.f) continue;
            published_extra.values[f]=(int)lroundf(100.f*d);
            ece_set_bit(&published_extra.available,f);
            if(ece_bits_cover(body_scene.visited,def->required)) {
                ece_set_bit(&published_extra.recent,f);
                if(body_request.id==def->id && body_request.durable && has && body_same(body_request.seen,v) &&
                   ece_bit(body_scene.can_apply,f) && published_extra.values[f]==body_request.value) body_complete(1);
            }
        }
    }
    published_body=v;
    recent_bones=ece_body_supported(body_scene.seen,v.sex!=0);
    if (!config && body_request.id && body_request.durable && body_same(body_request.seen,v)) {
        unsigned i=body_request.id-ECE_BODY_FIRST_ID;
        if ((available_before & recent_bones &
             body_scene.sliders.present & (1u<<i)) && v.values[i]==body_request.value)
            body_complete(1);
    }
    pthread_mutex_unlock(&body_lock);
}
static void body_edit(CPU *c) {
    if (!atomic_load(&body_pending)) return;
    pthread_mutex_lock(&body_lock);
    uint64_t now=skyrim_mobile_now();
    if (!body_request.id || body_request.durable || now<body_request.next_attempt) {
        pthread_mutex_unlock(&body_lock);
        return;
    }
    unsigned id=body_request.id; int value=body_request.value;
    SkyrimEceBodyView seen=body_request.seen;
    int option=body_option_locked(id);
    uint16_t bit=id>=902 && id<=915 ? (uint16_t)(1u<<(id-902)) : 0;
    bool valid=now<body_request.until && body_same(seen,published_body) &&
               ((published_body.supported & bit) || option>=0);
    bool current_bones=(recent_bones & bit) || (option>=0 && ece_bit(published_extra.recent,(unsigned)option));
    body_request.next_attempt=now+UINT64_C(100000000);
    pthread_mutex_unlock(&body_lock);
    SkyrimEceBodyView current={0};
    valid=valid && body_identity(seen.actor,&current) && body_same(current,seen);
    bool saved=valid && current_bones && (skyrim_ece_shortcut_slider_scale()==2 ?
        skyrim_ece_quest_edit_body_scaled(c,id,value):skyrim_ece_quest_edit_body(c,id,value));
    pthread_mutex_lock(&body_lock);
    if (body_request.id==id && body_request.value==value && body_same(seen,body_request.seen)) {
        if (!valid) body_complete(-1);
        else if (saved) body_request.durable=true;
    }
    pthread_mutex_unlock(&body_lock);
}
