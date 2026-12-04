/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "classic_mod_layout.h"
enum { GUEST_VA_END=0x2000000, Q=0x13500, ID=0x02000d64, HANDLER=0x24000, FILE2=0x28000,
       REG=0x13000, POLICY=0x13200, SCRIPT=0x14000, CLS=0x15000, NAME=0x16000,
       CHUNKS=0x18000, TEXT=0x30000, NPC=0x40000, PLAYER=0x50000, RACE=0x60000 };
typedef struct {uint32_t r[8];} CPU;
typedef struct Registration {
    struct Registration *next; uint64_t handle; uint32_t registry, kind; char *name, *callback;
} Registration;
static uint32_t mem[GUEST_VA_END/4], next=0x80000;
#define GPTR(a) ((uint8_t *)mem+(a))
#define M32(a) mem[(a)/4]
#define M8(a) (*GPTR(a))
#define ARG(i) M32(c->r[4]+4+4*(i))
#define RET(val,n) do {c->r[0]=(val); c->r[4]+=4+4*(n);return;} while(0)
static Registration event = {.handle=(UINT64_C(0xffff)<<32)|ID,.registry=REG,.kind=2,
    .name="ExCharGen_SetSliderPos",.callback="OnExCharGen_SetSliderPos"};
static Registration *registrations=&event;
static pthread_mutex_t event_lock=PTHREAD_MUTEX_INITIALIZER;
static const char *str(uint32_t p) {return (char*)GPTR(p);}
static uint32_t gmalloc(size_t n) {uint32_t p=next;next+=(n+3u)&~3u;assert(next<GUEST_VA_END);return p;}
static void gfree(uint32_t p) {(void)p;}
static void vm_string(CPU*c,uint32_t v,const char*s) {
    (void)c;size_t n=strlen(s)+1;uint32_t p=gmalloc(n);memcpy(GPTR(p),s,n);M32(v)=2;M32(v+4)=p;
}
static void vm_clear(CPU*c,uint32_t v) {(void)c;M32(v)=0;M32(v+4)=0;}
static bool classic_color_address(uint32_t p,unsigned n){return p>=0x10000 && !(p&3) && p<=GUEST_VA_END-n;}
static void(*visitor)(CPU*);
static uint32_t rt_thunk(void(*fn)(CPU*),const char*n){if(strstr(n,".Visit"))visitor=fn;return 0x88800;}
static unsigned refs, sends, errors, duplicate;
static void handle_ref(CPU*c,uint64_t h,int add){(void)c;assert(h==event.handle);if(add)++refs;else {assert(refs);--refs;}}
static void send_event(CPU*c,const Registration *r,const char*n,unsigned nvalues,uint32_t v){
    (void)c;assert(refs==1 && r->registry==REG && r->handle==event.handle && !strcmp(n,event.callback));
    assert(nvalues==4 && !strcmp(str(M32(v+4)),event.name) && !strcmp(str(M32(v+12)),"version,2,-46,25"));
    assert(M32(v+16)==4 && !M32(v+20) && !M32(v+24));++sends;
}
static uint32_t skse_virtual(CPU*c,uint32_t owner,unsigned slot,int n,const uint32_t*a){
    if(owner==POLICY){assert(slot==8 && n==3 && a[0]==0x4d && a[1]==ID && a[2]==0xffff);return Q;}
    assert(owner==REG && a[0]==ID && a[1]==0xffff);
    if(slot==0x1a){
        assert(n==3 && refs==1 && visitor);
        CPU frame=*c;frame.r[1]=a[2];frame.r[4]=0x123400;M32(frame.r[4]+4)=SCRIPT;
        visitor(&frame);
        if(duplicate){frame.r[4]=0x123400;visitor(&frame);}
        return 0;
    }
    assert(slot==0x22 && n==5 && a[2]==CLS+4);
    if(a[3]==10){M32(a[4])=2;M32(a[4]+4)=TEXT;}
    else{assert(a[3]==11);M32(a[4])=12;M32(a[4]+4)=CHUNKS;}
    return errors ? 0xce550000u : 0xce550001u;
}
static uint32_t skse_member(CPU*c,uint32_t pc,uint32_t self,int n,const uint32_t*a){
    (void)c;
    if(pc==0x451a30){assert(!self && n==1);return *a==ID?Q:RACE;}
    if(pc==0xc33e30){assert(self==CLS && n==1);return !strcmp(str(M32(*a)),"faceDataHolder")?10:11;}
    if(pc==0x401710){assert(self==CHUNKS+12 && !M32(self) && n==1 && !*a);M32(self)=5;M32(self+4)=1;return 0;}
    assert(pc==0xabc0 && !self && n==3 && a[0]==CHUNKS+12 && !a[1] && a[2]==5 && !M32(CHUNKS+16));
    M32(CHUNKS+12)=0;return 5;
}
static uint32_t classic_player_head(CPU *c,uint32_t *actor){(void)c;*actor=PLAYER;return NPC;}
static uint32_t skse_menu_view(const char*n){assert(!strcmp(n,"RaceSex Menu"));return 0;}
static void skse_gfx_read(CPU*c,uint32_t v,const char*t,uint32_t o){(void)c;(void)v;(void)t;(void)o;abort();}
static void skse_gfx_clean(CPU*c,uint32_t v){(void)c;(void)v;}
#include "classic_ece_quest_vm.h"
bool skyrim_vm_scope_current(SkyrimVmScope *out){ *out=(SkyrimVmScope){.registry=REG,.epoch=7}; return true; }
int main(void){
    M32(CLASSIC_DATA_HANDLER)=HANDLER;M32(HANDLER+CLASSIC_LOADED_COUNT)=3;
    M32(HANDLER+CLASSIC_LOADED_MODS+8)=FILE2;M8(FILE2+CLASSIC_FILE_INDEX)=2;
    strcpy((char*)GPTR(FILE2+CLASSIC_FILE_NAME),"CharacterMakingExtender.esp");
    M8(Q+0x12)=0x4d;M32(Q+0xc)=ID;M32(0x1ba7008)=POLICY;M32(POLICY)=0x10eba1c;
    M32(0x106b14c)=0xabc0;M32(SCRIPT+4)=CLS;M32(CLS+4)=NAME;strcpy((char*)GPTR(NAME),"zzCharacterMakingExtenderScript");
    CPU c={0};size_t len;char *out=malloc(44001);assert(out);
    M32(CHUNKS+8)=10;
    for(unsigned i=0;i<10;++i)M32(CHUNKS+0x14+i*8)=2;
    memset(GPTR(TEXT),'x',4000);vm_string(&c,CHUNKS+0x14,"end");
    assert(skse_ece_quest_read(&c,REG,out,&len) && len==4003 && !strcmp(out+4000,"end") && !refs && !M32(CHUNKS+12));
    M32(CHUNKS+0x1c)=0;
    assert(skse_ece_quest_read(&c,REG,out,&len) && len==4003);
    M32(CHUNKS+0x1c)=3;
    assert(!skse_ece_quest_read(&c,REG,out,&len));
    M32(CHUNKS+0x1c)=2;
    M8(TEXT+4000)='x';assert(!skse_ece_quest_read(&c,REG,out,&len) && !refs);M8(TEXT+4000)=0;
    M8(TEXT)=0;assert(!skse_ece_quest_read(&c,REG,out,&len) && !refs && !M32(CHUNKS+12));
    M32(CHUNKS+0x18)=0;assert(skse_ece_quest_read(&c,REG,out,&len) && len==0);
    strcpy((char*)GPTR(NAME),"OtherScript");assert(!skse_ece_quest_read(&c,REG,out,&len));
    strcpy((char*)GPTR(NAME),"zzCharacterMakingExtenderScript"); duplicate=1;
    assert(!skse_ece_quest_read(&c,REG,out,&len));duplicate=0;errors=1;
    assert(!skse_ece_quest_read(&c,REG,out,&len));errors=0;
    assert(skse_ece_quest_send(&c,REG,"version,2,-46,25") && sends==1 && !refs);
    assert(!skse_ece_light_registered(&c));
    event.name="ExCharGen_SetLight";event.callback="OnExCharGen_SetLight";
    assert(skse_ece_light_registered(&c) && !refs);
    event.name="ExCharGen_SetSliderPos";assert(!skse_ece_light_registered(&c));
    event.callback="SomethingElse";assert(!skse_ece_quest_send(&c,REG,"version,2,-46,25"));
    event.callback="OnExCharGen_SetSliderPos";strcpy((char*)GPTR(FILE2+CLASSIC_FILE_NAME),"Another.esp");
    assert(!skse_ece_quest_read(&c,REG,out,&len) && !refs);
    free(out);return 0;
}
