/* SPDX-License-Identifier: GPL-3.0-only */
#include "rt.h"
#include "rt_table.h"
#include "mod_ece_head_asset.h"
#include <assert.h>
#include <errno.h>

uint8_t *MEM;
static CPU caller;
static size_t offset;
static unsigned opens, closes;
static int fault;
enum { stream=0x10800, table=0x11000, read_method=0x999, payload=20519 };

CPU *rt_current_cpu(void) { return &caller; }
bool skyrim_fuz_app_stack(uint32_t teb,uint32_t *lo,uint32_t *hi) {
    if (teb != 0x30) return false;
    *lo=0x20000; *hi=0x90000;
    return true;
}
static uint32_t read_chunk(uint32_t dest, uint32_t count) {
    if (fault==2 && offset) return 0;
    if (count>3791) count=3791; /* A healthy stream can short-read. */
    for (unsigned i=0;i<count;i++) MEM[dest+i]=(uint8_t)(offset+i);
    offset+=count;
    return count;
}
#ifdef TEST_LIFT
void f_B083E0(CPU *);
void rt_call_ic(CPU *c, uint32_t target, const FnEntry **cache) {
    (void)cache;
    assert(target==read_method && c->r[1]==stream);
    uint32_t sp=c->r[4], actual=M32(sp+16);
    assert(M32(sp+12)==0);
    M32(actual)=read_chunk(M32(sp+4),M32(sp+8));
    M32(actual+4)=0;
    c->r[0]=0;
    c->r[4]+=20;
}
#endif
uint32_t rt_invoke(CPU *c,uint32_t addr,int n,const uint32_t *a) {
    uint32_t obj=c->r[1];
    assert(c!=&caller && c->fs_base==caller.fs_base);
    if(addr==0xb08630) {
        assert(n==2 && a[1]==0 && !strcmp((char *)MEM+a[0],"meshes\\actors\\head.nif"));
        opens++; offset=0;
        M32(obj)=0x111eaf8; M32(obj+12)=a[0]; M32(obj+4)=fault==1?0:stream;
        M8(obj+8)=fault!=1; M32(stream)=table; M32(stream+4)=payload; M32(table+0x18)=read_method;
        return obj;
    }
    if(addr==0xb08970) {
        assert(n==1 && !a[0]); closes++; return 0;
    }
    assert(addr==0xb083e0 && n==2 && M32(obj)==stream);
#ifdef TEST_LIFT
    uint32_t sp=(c->r[4]-=12);
    M32(sp)=0; M32(sp+4)=a[0]; M32(sp+8)=a[1];
    f_B083E0(c);
    return c->r[0];
#else
    uint32_t got=read_chunk(a[0],a[1]);
    M8(obj+4)=got!=0;
    return got;
#endif
}
int main(void) {
    MEM=calloc(1,0xa0000); assert(MEM);
    caller.r[4]=0x8f000; caller.fs_base=0x30;
    CPU initial=caller;
    uint8_t *bytes=NULL;
    size_t length=0;
    assert(!skyrim_ece_read_head_asset(&caller,"actors/head.nif",payload,&bytes,&length));
    assert(length==payload);
    for(size_t i=0;i<length;i++) assert(bytes[i]==(uint8_t)i);
    free(bytes);
    const char *path="meshes/actors/head.nif";
    assert(skyrim_ece_read_head_asset(&caller,path,8,&bytes,&length)==EFBIG);
    fault=1;
    assert(skyrim_ece_read_head_asset(&caller,path,payload,&bytes,&length)==ENOENT);
    fault=2;
    assert(skyrim_ece_read_head_asset(&caller,path,payload,&bytes,&length)==EIO);
    assert(!bytes && !length && opens==4 && closes==4);
    const char *invalid[]={"../a.nif","/a.nif","a//a.nif","C:/a.nif","foo.txt"};
    for(unsigned i=0;i<sizeof invalid/sizeof invalid[0];i++)
        assert(skyrim_ece_read_head_asset(&caller,invalid[i],payload,&bytes,&length)==EINVAL);
    assert(opens==4 && !memcmp(&initial,&caller,sizeof caller));
    free(MEM);
}
