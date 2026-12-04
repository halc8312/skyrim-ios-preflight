/* SPDX-License-Identifier: GPL-3.0-only */
#include "funcs_exe.h"
#include "lift_prelude.h"
#include "PcGuestEceEdit.h"
#include "ece_quest_face.h"
#include "mod_ece_profile.h"
#include "mod_ece_body_config.h"
#include "mod_ece_race.h"
#include "mod_ece_request.h"
#include "mod_ece_shortcut.h"
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
enum { PLAYER=0x10000, BASE=0x12000, LOADED=0x13000, RACE=0x14000, WORLD=0x16000,
    HEAD=0x17000, NAME=0x18000, STACK=0x20000, RECORD=0x21000, EMPTY=0x22000, LIMIT=0x1b30000 };
static uint8_t ram[LIMIT]; uint8_t *MEM=ram;
#define GUEST_VA_END LIMIT
static unsigned long long time_now;
static SkyrimEceView scope={.enabled=true,.scope={.profile_generation=5}};
static struct { unsigned body_groups; EceBodyConfig *body_config[SKYRIM_ECE_BODY_GROUPS]; bool ygnord; } launch;
static EceBodySliders wire;
static bool ack;
static unsigned scale=1;
unsigned skyrim_ece_shortcut_slider_scale(void) {return scale;}
static unsigned writes;
static uint64_t wire_revision;
CPU *skyrim_ece_body_guest_cpu;
static CPU cpu;
bool skyrim_ece_quest_edit_body(CPU *c,unsigned id,int d) {
    assert(c==&cpu && ((id==902 && d==15) || (id==1342 && (d==15 || d==150))));
    ++writes;
    if(ack && id==902) { wire.present=1;wire.delta[0]=.15f; }
    if(ack && id==1342) {
        char *text=NULL;size_t n=0;
        static const char original[]="version,2,33,0,99998,0";
        assert(ece_quest_face_replace_body_scaled(original,sizeof original-1,id,d,scale,&text,&n)==ECE_VERTEX_OK);
        EceQuestFace parsed;
        assert(ece_quest_face_read(text,n,&parsed)==ECE_VERTEX_OK);
        wire=parsed.body; free(text);
    }
    if(ack) ++wire_revision;
    return ack;
}
bool skyrim_ece_quest_edit_body_scaled(CPU *c,unsigned id,int d) {
    return skyrim_ece_quest_edit_body(c,id,d);
}
uint64_t skyrim_ece_quest_body_revision_hint(void) { return (wire.present || wire.extra.count) ? wire_revision : 0; }
bool skyrim_ece_quest_body_current(uint32_t race,unsigned sex,uint64_t *rev,EceBodySliders *out) {
    assert(race==0x13746 && sex==1); *rev=wire_revision; *out=wire; return wire.present || wire.extra.count;
}
uint64_t skyrim_mobile_now(void) { return time_now; }
SkyrimEceView skyrim_ece_request_snapshot(void) { return scope; }
enum SkyrimEceEntry skyrim_ece_shortcut_entry(void) { return SKYRIM_ECE_ENTRY_JOURNAL; }
static bool field(uint32_t address,unsigned off,void *out,size_t n) {
    if (address<0x10000 || (uint64_t)address+off+n>LIMIT) return false;
    memcpy(out,ram+address+off,n);return true;
}
static bool w32(uint32_t a,unsigned off,uint32_t *out) {
    return !(a&3) && field(a,off,out,4);
}
#include "mod_ece_body_game.h"

bool skyrim_ece_nose_commit_notify(CPU *c, enum SkyrimEceCommitEvent event,uint32_t node,SkyrimEceCommit *arg) {
    assert(event==SkyrimEceBodyLocal && c==&cpu);
    return body_local(c,node,(SkyrimEceLocalTransform *)arg);
}
static bool flat;
static void refresh(void) {
    cpu=(CPU){.r={0,flat?WORLD:HEAD,0,0,STACK}};
    if (flat) f_ABDEC0(&cpu); else f_AB5370(&cpu);
    assert(cpu.r[4]==STACK+4);
}
static void run_frame(void) {
    body_scene.skip=0;
    assert(body_begin(&cpu,PLAYER));
    skyrim_ece_body_guest_cpu=&cpu;
    refresh();
    skyrim_ece_body_guest_cpu=NULL;
    body_end(&cpu,PLAYER);
}
static void identity(uint32_t transform,float scale) {
    MF32(transform)=MF32(transform+16)=MF32(transform+32)=1;
    MF32(transform+48)=scale;
}
static void check_slider_ranges(void) {
    const uint32_t all=(1u<<JointCount)-1;
    uint16_t female=ece_body_supported(all,true),male=ece_body_supported(all,false);
    assert((female^male)==((1u<<(911-902))|(1u<<(912-902))));
    EceBodySliders values={.present=female};
    for(unsigned id=902;id<=915;++id) values.delta[id-902]=ece_body_limit(id)/100.f;
    EceBodyPose pose;
    ece_body_pose(&pose,&values,all,true);
    assert(fabsf(pose.joint[Head].scale-1)<1e-5 && pose.joint[Head].set_scale);
    assert(pose.joint[HeadPos].z==2 && pose.joint[HeadPos].set_position && !pose.joint[Neck].set_position);
    assert(fabsf(pose.joint[HandL].scale-1.2f*.8517f)<1e-5 && pose.joint[HandL].scale==pose.joint[HandR].scale);
    assert(fabsf(pose.joint[ThighL].scale-1.1f)<1e-5 && fabsf(pose.joint[CalfR].scale-1.02f)<1e-5);
    assert(fabsf(pose.joint[BreastR].scale-1.9f)<1e-5 && pose.joint[BreastR].scale==pose.joint[ButtL].scale);
    assert(fabsf(pose.joint[Waist1].y+3)<1e-5 && fabsf(pose.joint[Waist2].y-2.5f)<1e-5);
    assert(fabsf(pose.joint[Quiver].scale-1.99f)<1e-5 && fabsf(pose.joint[Weapon].scale-1)<1e-5);
    values.delta[904-902]=-.1f;
    ece_body_pose(&pose,&values,all & ~(1u<<HeadPos),false);
    assert(fabsf(pose.joint[HandR].scale-1.2f)<1e-5 && !pose.joint[BreastR].set_scale);
    assert(pose.joint[Neck].z==2 && !pose.joint[HeadPos].set_position);
    assert(fabsf(pose.joint[Pelvis].scale-.9f)<1e-5 && fabsf(pose.joint[Sword].scale-1.08f)<1e-5);
    values.unsupported=1u<<(902-902);
    ece_body_pose(&pose,&values,1u<<Head,true);
    assert(!pose.joint[Head].set_scale && !pose.joint[HandR].set_scale && !pose.joint[Waist2].set_position);
}
int main(void) {
    check_slider_ranges();
    launch.body_groups=1u<<SKYRIM_ECE_REFERENCE_HUMAN;
    M32(0x1b2e8e4)=PLAYER; M8(PLAYER+0x12)=0x3e; M32(PLAYER+0xc)=0x14; M32(PLAYER+0x24)=BASE;
    M8(BASE+0x12)=0x2b; M32(BASE+0xc)=7; M8(BASE+0x24)=1; M32(BASE+0xc4)=RACE; M32(PLAYER+0x130)=RACE;
    M8(RACE+0x12)=0xe; M32(RACE+0xc)=0x13746; M32(PLAYER+0x44)=LOADED; M32(LOADED+0x20)=WORLD;
    M32(HEAD+8)=NAME; strcpy((char *)ram+NAME,"NPC Head [Head]"); M32(HEAD+0x18)=WORLD;
    identity(WORLD+0x54,2); identity(HEAD+0x20,.75f);
    run_frame();
    assert(MF32(HEAD+0x84)==1.5f && skyrim_ece_body_view().supported==1);
    assert(!skyrim_ece_body_request(skyrim_ece_body_view(),905,15));
    assert(skyrim_ece_body_request(skyrim_ece_body_view(),902,15));
    body_edit(&cpu); assert(writes==1 && !skyrim_ece_body_result());
    ack=true; time_now+=100000000; body_edit(&cpu); assert(writes==2 && !skyrim_ece_body_result());
    run_frame(); assert(skyrim_ece_body_result()==1);
    for(unsigned i=0;i<3;++i) {
        run_frame(); assert(fabsf(MF32(HEAD+0x84)-2.30f)<1e-5 && MF32(HEAD+0x50)==.75f);
    }
    /* Another root cannot see character transforms, even when the same
     * interned bone name appears on that root in a nested update. */
    M32(HEAD+0x18)=EMPTY; identity(EMPTY+0x54,2); run_frame();
    assert(MF32(HEAD+0x84)==1.5f && !body_scene.seen);
    M32(HEAD+0x18)=WORLD;
    /* Uninstantiated bone. Exercise both the root-relative and the
     * parent-record composition sites in the real fixed Flat tree. */
    flat=true; M32(WORLD)=0x11186a4; M32(WORLD+0xb8)=2; M32(WORLD+0xc0)=RECORD;
    M16(RECORD+0x68)=0xffff; M32(RECORD+0x74)=NAME; identity(RECORD,.75f);
    uint32_t child=RECORD+0x78; M16(child+0x68)=0; identity(child,.5f); M32(child+0x74)=NAME+64;
    strcpy((char *)ram+NAME+64,"Unedited");
    run_frame(); run_frame();
    assert(fabsf(MF32(RECORD+0x64)-2.30f)<1e-5 && fabsf(MF32(child+0x64)-1.15f)<1e-5);
    assert(MF32(RECORD+0x30)==.75f && MF32(child+0x30)==.5f);
    M32(RECORD+0x74)=NAME+64; M32(child+0x74)=NAME; run_frame(); run_frame();
    assert(MF32(RECORD+0x64)==1.5f && fabsf(MF32(child+0x64)-1.725f)<1e-5);
    assert(MF32(child+0x30)==.5f);
    /* Same save and same live skeleton. An authoritative complete snapshot
     * may remove the field entirely, or explicitly set the ECE neutral.
     * Recompose the flattened child against the real parent in both cases. */
    wire.delta[0]=0; ++wire_revision;
    run_frame(); assert(MF32(child+0x64)==1.5f && MF32(child+0x30)==.5f);
    wire=(EceBodySliders){0}; ++wire_revision;
    run_frame(); assert(MF32(child+0x64)==.75f && MF32(child+0x30)==.5f);
    SkyrimEceBodyView old=skyrim_ece_body_view();
    ++scope.scope.profile_generation; wire=(EceBodySliders){0};
    assert(!skyrim_ece_body_request(old,902,15));
    run_frame(); assert(MF32(child+0x64)==.75f);
    /* Repeat with optional settings. A missing XPMS bone never exposes an
     * action. Only the original quest acknowledgement and a pose carrying
     * that exact displacement can signal success. */
    const char input[]="$CME_HeadForward,1342,202,Dummy,1,+CME Neck [Neck],x,0,3,0\n"
                       "$CME_ClavZ,1320,202,Dummy,1,+Equipment Helper,x,0,0,3\n";
    EceBodyConfig *config=ece_body_config_parse((const uint8_t*)input,sizeof input-1);
    assert(config && config->fields==2);
    launch.body_config[SKYRIM_ECE_REFERENCE_HUMAN]=config;
    scope.scope.profile_generation++;
    strcpy((char*)ram+NAME,"CME Neck [Neck]");
    flat=false; run_frame();
    SkyrimEceBodyView optional=skyrim_ece_body_view();
    unsigned id,group;const char *key;int value;
    assert(skyrim_ece_body_option(optional,0,&id,&key,&group) && id==1342 && !group);
    assert(!skyrim_ece_body_option(optional,1,&id,&key,&group));
    assert(!skyrim_ece_body_request(optional,1320,15));
    assert(skyrim_ece_body_request(optional,1342,15));
    ack=false; body_edit(&cpu);run_frame();assert(!skyrim_ece_body_result());
    ack=true;time_now+=100000000;body_edit(&cpu);run_frame();
    assert(skyrim_ece_body_result()==1 && skyrim_ece_body_value(optional,1342,&value) && value==15);
    assert(fabsf(MF32(HEAD+0x7c)-.9f)<1e-5 && MF32(HEAD+0x48)==0.f);
    /* Original optional sliderScale doubles a position-only range safely
     * through the same numeric entry, game pose and durable readback. */
    assert(!skyrim_ece_body_request(optional,1342,150));
    scale=2;ece_body_config_range(config,2);
    int mn=0,mx=0;assert(skyrim_ece_body_range(optional,1342,&mn,&mx) && mn==-200 && mx==200);
    assert(skyrim_ece_body_request(optional,1342,150));
    time_now+=100000000;body_edit(&cpu);run_frame();
    assert(skyrim_ece_body_result()==1 && fabsf(MF32(HEAD+0x7c)-9.f)<1e-5);
    /* A complete zero and an omitted field must both leave the previous
     * +9 world displacement behind on the very next unchanged skeleton. */
    wire.extra.value[ece_body_extra_index(1342)]=0; ++wire_revision;
    run_frame(); assert(MF32(HEAD+0x7c)==0.f);
    wire=(EceBodySliders){0}; ++wire_revision;
    MF32(HEAD+0x48)=.375f;
    run_frame(); assert(MF32(HEAD+0x7c)==.75f && MF32(HEAD+0x48)==.375f);
    scale=1;
    /* A replaced beast head using a human CharGen source cannot acquire
     * the original Argonian/Khajiit fallback table. */
    M32(RACE+0xc)=0x13745;
    launch.body_groups|=1u<<SKYRIM_ECE_BODY_BEAST;
    uint32_t part=BASE+0x600, part_list=BASE+0x400, tri_name=NAME+0x100;
    M32(BASE+0x14c)=part_list;M8(BASE+0x150)=1;M32(part_list)=part;
    M32(part+0x3c)=1; M32(part+0xc)=0x51612; M32(part+0x7c)=tri_name;
    strcpy((char*)ram+tri_name,"ACTORS\\Character\\Character Assets\\FemaleHeadKhajiitChargen.tri");
    SkyrimEceBodyView beast={0};
    assert(body_identity(PLAYER,&beast) && beast.race==0x13745);
    strcpy((char*)ram+tri_name,"Actors/Character/Character Assets/FemaleHeadChargen.tri");
    assert(!body_identity(PLAYER,&beast));
    free(config);
    return 0;
}
