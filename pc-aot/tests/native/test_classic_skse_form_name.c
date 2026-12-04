/* SPDX-License-Identifier: GPL-3.0-only */
#include "skse_compat.h"
#include <assert.h>
#include <stdint.h>
#include <string.h>
#ifdef SKYRIM_IOS_MOD_HOOKS
enum { GUEST_VA_END=0x2000000, RECEIVER=0x12000, IDENT=0x13000, POLICY=0x14000, FORM=0x15000,
       FULL=0x16000, NAME=0x17000 };
static uint32_t guest[GUEST_VA_END/4], kind, locked, resolved, dynas;
typedef struct {uint32_t r[8];} CPU;
#define M32(p) guest[(p)/4]
#define M8(p) ((uint8_t*)guest)[p]
static const char *str(uint32_t p){return (char*)&M8(p);}
static uint32_t rt_invoke(CPU*c,uint32_t pc,int n,const uint32_t *a) {
    assert(pc==0xc307c0 && !n && !a && c->r[1]==IDENT); ++locked; c->r[2]=0xffff;return 0x13746;
}
static uint32_t skse_virtual(CPU*c,uint32_t self,unsigned slot,int n,const uint32_t *a) {
    assert(c->r[1]==77 && self==POLICY && slot==8 && n==3 && !a[0] && a[1]==0x13746 && a[2]==0xffff);
    ++resolved;return FORM;
}
static uint32_t skse_member(CPU*c,uint32_t pc,uint32_t self,int n,const uint32_t *a){
    assert(c->r[2]==22 && pc==0xf51dae && !self && n==5 && a[0]==FORM && !a[1] && a[2]==0x123b000 &&
           a[3]==0x123b0d8 && !a[4]);++dynas;return kind?FULL:0;
}
static char out[64];
static void vm_string(CPU*c,uint32_t dest,const char*n){(void)c;assert(dest==111 && strlen(n)<sizeof out);strcpy(out,n);}
#include "classic_skse_form_receiver.h"
#include "classic_skse_form_name.h"
#endif
int main(void){
    unsigned count, found=0;const SkseNative *table=skse_native_table(&count);
    for(unsigned i=0;i<count;++i)if(!strcmp(table[i].class_name,"Form")&&!strcmp(table[i].name,"GetName")){
#ifdef SKYRIM_IOS_MOD_HOOKS
        assert(table[i].operation==(S_METHOD|S_FORM_NAME)&&!table[i].argc&&table[i].result==2);
#endif
        ++found;
    }
#ifdef SKYRIM_IOS_MOD_HOOKS
    assert(found==1);
    CPU c={.r={0,77,22}};
    M32(RECEIVER)=0x18000;M32(RECEIVER+4)=IDENT;M32(0x1ba7008)=POLICY;M32(POLICY)=0x10eba1c;
    M32(FULL+4)=NAME;strcpy((char*)str(NAME),"ノルド");
    kind=1;assert(classic_skse_form_name(&c,RECEIVER,111)&&!strcmp(out,"ノルド"));
    kind=0;assert(classic_skse_form_name(&c,RECEIVER,111)&&!out[0]);
    M32(RECEIVER+4)=3;assert(classic_skse_form_name(&c,RECEIVER,111)&&!out[0]);
    assert(locked==2 && resolved==2 && dynas==2);
#else
    assert(!found);
#endif
    return 0;
}
