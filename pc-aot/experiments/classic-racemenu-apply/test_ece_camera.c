/* SPDX-License-Identifier: GPL-3.0-only */
#include "classic_vm_epoch.h"
#include "mod_ece_camera.h"
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef OWNED_CAMERA
#include "funcs_exe.h"
#include "lift_prelude.h"
#else
typedef struct CPU {uint32_t r[8];} CPU;
#define M32(a) (*(uint32_t *)(MEM+(a)))
#define MF32(a) (*(float *)(MEM+(a)))
#endif
enum { LIMIT=0x1400000,PLAYER=0x15000,ROOT=0x16000,NODE=0x17000,ARRAY=0x18000,NAME=0x19000,
       VIEW=0x1a000,STACK=0x30000,ALLOC=0x40000 };
static uint8_t ram[LIMIT];uint8_t *MEM=ram;
static CPU cpu;
static SkyrimVmScope vm={.epoch=14,.registry=0x21000};
static SkyrimEceView shown={.scope={.profile_generation=7,.menu_generation=8},.menu_open=true,.enabled=true,
    .player_race=0x13746,.player_female=true};
static unsigned allocated,frees,lookups,world,light_calls,zoom_calls;
static uint32_t movie=VIEW,cursor=ALLOC;
static int zoom,light,mode;
static double preferred=45,default_fov=80;
static bool registration=true;
SkyrimEceView skyrim_ece_request_snapshot(void){return shown;}
bool skyrim_vm_scope_current(SkyrimVmScope *scope){ *scope=vm;return vm.registry!=0; }
static bool field(uint32_t p,unsigned off,void *out,size_t n){
    if(p<0x10000 || (uint64_t)p+off+n>LIMIT) return false;
    memcpy(out,MEM+p+off,n);return true;
}
static bool w32(uint32_t p,unsigned off,uint32_t *v){return !(p&3) && field(p,off,v,4);}
uint32_t gmalloc(uint32_t size){uint32_t r=cursor;cursor+=(size+7)&~7u;assert(cursor<LIMIT);++allocated;return r;}
void gfree(uint32_t p){assert(p>=ALLOC && p<cursor);++frees;}
uint32_t gstrdup(const char*s){uint32_t p=gmalloc((uint32_t)strlen(s)+1);strcpy((char*)MEM+p,s);return p;}
uint32_t skse_menu_view(const char*n){assert(!strcmp(n,"RaceSex Menu"));++lookups;return movie;}
bool skse_ece_light_registered(CPU *c){assert(c==&cpu);return registration;}
void skse_gfx_clean(CPU *c,uint32_t t){assert(c==&cpu);memset(MEM+t,0,16);}
void skse_gfx_read(CPU *c,uint32_t view,const char *name,uint32_t t){
    assert(c==&cpu && view==movie);memset(MEM+t,0,16);
    const char *fieldname=strrchr(name,'.')+1;
    if(!strcmp(fieldname,"RaceSexPanelsInstance")) {M32(t)=0x55500;M32(t+4)=8;M32(t+8)=0x66600;return;}
    double d=0;
    if(!strcmp(fieldname,"Mode")) d=mode;
    else if(!strcmp(fieldname,"NAME_ENTRY")) d=3;
    else if(!strcmp(fieldname,"iExCharGenLightState")) d=light;
    else if(!strcmp(fieldname,"iExCharGenIsZoom")) d=zoom;
    else {assert(!strcmp(fieldname,"iExCharGenZoomFov"));d=preferred;}
    M32(t+4)=3;memcpy(MEM+t+8,&d,8);
}
void skse_gfx_number(CPU *c,uint32_t panel,const char*n,double d){
    assert(c==&cpu && M32(panel+8)==0x66600);
    if(!strcmp(n,"iExCharGenLightState")) light=(int)d;
    else if(!strcmp(n,"iExCharGenZoomFov")) preferred=d;
    else {assert(!strcmp(n,"iExCharGenDefaultFov"));default_fov=d;}
}
#ifdef OWNED_CAMERA
void rt_call(CPU *c,uint32_t target){(void)c;(void)target;abort();}
#endif
uint32_t skse_member(CPU*c,uint32_t pc,uint32_t self,int count,const uint32_t*a){
    assert(c==&cpu);
    if(pc==0xab8f30){
        assert(self==NODE && count==1 && M32(*a)==0);++world;
#ifdef OWNED_CAMERA
        CPU frame=*c;frame.r[1]=self;frame.r[4]=STACK;M32(STACK+4)=*a;
        f_AB8F30(&frame);assert(frame.r[4]==STACK+8);
#endif
        return 0;
    }
    assert(pc==0x922ed0 && self==0x55500 && count==6 && a[0]==0x66600 && a[5]);
    if(!strcmp((char*)MEM+a[2],"ExCharGenChangeLight")) {
        assert(a[3]==0 && a[4]==0);++light_calls;light=(light+1)%5;return 1;
    }
    assert(!strcmp((char*)MEM+a[2],"ExCharGenChangeZoom") && a[4]==1 && M32(a[3]+4)==3);
    double next;memcpy(&next,MEM+a[3]+8,8);
    assert(next!=2 || zoom!=0);zoom=(int)next;++zoom_calls;return 1;
}
#undef GUEST_VA_END
#define GUEST_VA_END LIMIT
#include "mod_ece_camera_game.h"
static void issue(SkyrimEceCameraControl kind,int value,bool expect){
    assert(skyrim_ece_camera_request(shown,kind,value));ece_camera_pump(&cpu);
    assert(skyrim_ece_camera_result()==(expect?1:-1) && !skyrim_ece_camera_result() && allocated==frees);
}
static void camera_setup(void){
    M32(0x12e7288)=PLAYER;M32(PLAYER)=0x10e3244;M32(PLAYER+0x1c)=ROOT;MF32(PLAYER+0xb0)=80;MF32(PLAYER+0xac)=72;
    M32(ROOT+0xac)=ARRAY;M32(ROOT+0xb0)=2;M32(ROOT+0xb4)=1;M32(ARRAY+4)=NODE;M32(NODE)=0x1117cfc;
    M32(NODE+0x18)=ROOT;M32(NODE+8)=NAME;strcpy((char*)MEM+NAME,"WorldRoot Camera");
    for(unsigned i=0;i<3;++i){MF32(ROOT+0x54+i*16)=1;MF32(NODE+0x20+i*16)=1;}
    MF32(ROOT+0x84)=MF32(NODE+0x50)=1;MF32(NODE+0x44)=11;
    MF32(NODE+0xe8)=-1;MF32(NODE+0xec)=1;MF32(NODE+0xf0)=1;MF32(NODE+0xf4)=-1;MF32(NODE+0xf8)=1;MF32(NODE+0xfc)=1000;
}
#ifdef OWNED_CAMERA
static void world_matches_local(void){
    for(unsigned i=0;i<12;++i){
        float observed=MF32(NODE+0x54+i*4), expected=MF32(NODE+0x20+i*4);
        if(fabsf(observed-expected)>0.00001f) fprintf(stderr,"world[%u]=%f local[%u]=%f\n",i,observed,i,expected);
        assert(isfinite(observed) && fabsf(observed-expected)<0.00001f);
    }
}
#endif
int main(int argc,char **argv){
    if(argc==3){
        float pose[12];camera_pose(atoi(argv[1]),atoi(argv[2]),pose);
        for(unsigned i=0;i<9;++i) printf("%.9g ",pose[i]);
        puts("");return 0;
    }
    camera_setup();ece_camera_pump(&cpu);assert(!lookups);
    for(int k=0;k<5;k++) issue(SKYRIM_ECE_LIGHT,k,true);
    assert(light==4 && light_calls==5);
    registration=false;issue(SKYRIM_ECE_LIGHT,0,false);assert(light==4 && light_calls==5);registration=true;
    mode=3;issue(SKYRIM_ECE_FOV,30,false);mode=0;assert(preferred==45 && MF32(PLAYER+0xac)==72);
    assert(!skyrim_ece_camera_request(shown,SKYRIM_ECE_ZOOM,3) && !skyrim_ece_camera_request(shown,SKYRIM_ECE_FOV,121));
    issue(SKYRIM_ECE_FOV,35,true);assert(zoom_calls==2 && zoom==2 && MF32(PLAYER+0xac)==35 && preferred==35);
    issue(SKYRIM_ECE_ZOOM,1,true);assert(zoom==1 && MF32(PLAYER+0xac)==default_fov);
    issue(SKYRIM_ECE_ZOOM,0,true);assert(zoom==0);
    unsigned calls=lookups;for(unsigned i=0;i<120;i++)ece_camera_pump(&cpu);assert(lookups==calls);
    MF32(PLAYER+0xac)=68;issue(SKYRIM_ECE_FOV,120,true);
    float baseline[12];memcpy(baseline,MEM+NODE+0x20,sizeof baseline);
    issue(SKYRIM_ECE_CENTER,0,true);assert(world && MF32(NODE+0x44)==0);
#ifdef OWNED_CAMERA
    float projection[16];memcpy(projection,MEM+NODE+0xa8,sizeof projection);
    for(unsigned i=0;i<16;i++)assert(isfinite(projection[i]));
    world_matches_local();
#endif
    for(unsigned i=0;i<5;i++){issue(SKYRIM_ECE_PAN_X,5,true);issue(SKYRIM_ECE_PAN_Y,-5,true);}
    assert(camera_scene.horizontal==15 && camera_scene.vertical==-10);
#ifdef OWNED_CAMERA
    world_matches_local();assert(memcmp(projection,MEM+NODE+0xa8,sizeof projection));
#endif
    SkyrimEceView stale=shown;assert(skyrim_ece_camera_request(shown,SKYRIM_ECE_LIGHT,2));
    assert(!skyrim_ece_camera_request(shown,SKYRIM_ECE_LIGHT,3));shown.menu_open=false;ece_camera_pump(&cpu);
    assert(skyrim_ece_camera_result()==-1 && light==4 && !memcmp(baseline,MEM+NODE+0x20,sizeof baseline) && MF32(PLAYER+0xac)==68);
    assert(!skyrim_ece_camera_request(stale,SKYRIM_ECE_CENTER,0));shown.menu_open=true;++shown.scope.menu_generation;
    issue(SKYRIM_ECE_PAN_X,-5,true);issue(SKYRIM_ECE_FOV,45,true);
    MF32(NODE+0x44)=17;MF32(PLAYER+0xac)=66;shown.menu_open=false;ece_camera_pump(&cpu);
    assert(MF32(NODE+0x44)==17 && MF32(PLAYER+0xac)==66);
    shown.menu_open=true;++shown.scope.menu_generation;issue(SKYRIM_ECE_FOV,35,true);++vm.epoch;ece_camera_pump(&cpu);
    assert(MF32(PLAYER+0xac)==35 && !camera_scene.fov);
    strcpy((char*)MEM+NAME,"Other");issue(SKYRIM_ECE_PAN_X,5,false);assert(MF32(NODE+0x44)==17);
    return 0;
}
