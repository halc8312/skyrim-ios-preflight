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
static struct { unsigned body_groups; EceBodyConfig *body_config[4]; bool ygnord; } launch;
static EceBodySliders wire;
static bool ack;
static unsigned writes;
CPU *skyrim_ece_body_guest_cpu;
static CPU cpu;
bool skyrim_ece_quest_edit_body(CPU *c,unsigned id,int d) {
    assert(c==&cpu && id==902 && d==15);
    ++writes;
    if (ack) { wire.present=1; wire.delta[0]=.15f; }
    return ack;
}
uint64_t skyrim_ece_quest_body_revision_hint(void) { return wire.present ? 3 : 0; }
bool skyrim_ece_quest_body_current(uint32_t race,unsigned sex,uint64_t *rev,EceBodySliders *out) {
    assert(race==0x13746 && sex==1); *rev=3; *out=wire; return !!wire.present;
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
    SkyrimEceBodyView old=skyrim_ece_body_view();
    ++scope.scope.profile_generation; wire=(EceBodySliders){0};
    assert(!skyrim_ece_body_request(old,902,15));
    run_frame(); assert(MF32(child+0x64)==.75f);
    return 0;
}
