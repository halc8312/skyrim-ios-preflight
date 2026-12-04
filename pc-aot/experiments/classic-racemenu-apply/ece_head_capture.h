/* SPDX-License-Identifier: GPL-3.0-only */
/* Included by the stock geometry lease. A snapshot owns no guest pointers
 * when returned. Require every visible child to resolve to an equipped
 * head part or one of its extra parts (hairlines and left/right eyes). */
#include "mod_ece_head_mesh.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
_Static_assert((unsigned)ECE_HEAD_EXPORT_PARTS<=(unsigned)ECE_HEAD_PART_LIMIT,"retained head lock capacity");
typedef struct {
    uint32_t part,path,name,type;
} ExportModel;
typedef struct {
    uint32_t geometry,data;
    unsigned model;
} ExportShape;
typedef struct {
    ExportModel models[ECE_HEAD_EXPORT_PARTS*2]; unsigned models_count;
    ExportShape shapes[ECE_HEAD_EXPORT_PARTS]; unsigned shapes_count;
    uint32_t ancestry[16];
} ExportScene;

static bool export_models(ExportScene *s,uint32_t part,unsigned depth) {
    if (!part) return true;
    for (unsigned i=0;i<s->models_count;++i) if (s->models[i].part==part) return true;
    if (depth>=8 || s->models_count==ECE_HEAD_EXPORT_PARTS*2 || !same(part,0,HEAD)) return false;
    ExportModel *m=&s->models[s->models_count++];
    m->part=part;
    uint32_t list,allocated,count;
    if(!word(part,0x20,&m->path)||!word(part,0x94,&m->name)||!word(part,0x3c,&m->type)||
       !word(part,0x40,&list)||!word(part,0x44,&allocated)||!word(part,0x48,&count)||
       count>allocated || count>ECE_HEAD_EXPORT_PARTS) return false;
    for(unsigned i=0;i<count;++i){uint32_t child;if(!word(list,4*i,&child)||!export_models(s,child,depth+1))return false;}
    return true;
}
static bool export_tree(ExportScene *s,uint32_t current,uint32_t parent,unsigned depth) {
    uint32_t vt,name;
    if(depth>=16 || !word(current,0,&vt) || !word(current,8,&name) ||
       (parent && !same(current,0x18,parent)))return false;
    for(unsigned i=0;i<depth;++i)if(s->ancestry[i]==current)return false;
    s->ancestry[depth]=current;
    if(vt==SHAPE){
        if(s->shapes_count==ECE_HEAD_EXPORT_PARTS)return false;
        unsigned selected=UINT_MAX;
        for(unsigned i=0;i<s->models_count;++i)if(s->models[i].name==name && s->models[i].path){
            if(selected!=UINT_MAX)return false;
            selected=i;
        }
        if(selected==UINT_MAX)return false;
        ExportShape *q=&s->shapes[s->shapes_count++];
        q->geometry=current;q->model=selected;
        if(!word(current,0xb0,&q->data)||!same(q->data,0,DATA))return false;
        for(unsigned j=0;j+1<s->shapes_count;++j)
            if(s->shapes[j].geometry==current || s->shapes[j].model==selected)return false;
        return true;
    }
    /* Reject unsupported geometry rather than silently omitting a part. */
    uint32_t child_list,span;
    if(!same(vt,0x9c,0xaae1d0) || !word(current,0xac,&child_list) || !word(current,0xb0,&span))return false;
    unsigned n=span>>16;
    if(n>(span&0xffffu) || n>64)return false;
    for(unsigned i=0;i<n;++i){
        uint32_t child;
        if(!word(child_list,i*4,&child) || (child && !export_tree(s,child,current,depth+1)))return false;
    }
    return true;
}
static bool export_string(uint32_t addr,char *to,size_t cap){
    unsigned n;
    return path_length(addr,&n) && n && n<cap && scope.read(scope.context,addr,to,n+1);
}
static bool export_coords(ExportShape q,ExportModel m,uint32_t npc,EceHeadExportShape *out,size_t *used){
    uint32_t n,index,points,xyz,nt;
    if(!same(q.geometry,0xb0,q.data)||!word(q.data,8,&n)||!word(q.data,0x48,&nt)||
       !word(q.data,0x4c,&points)||!word(q.data,0x50,&index)||!word(q.data,0x20,&xyz))return false;
    n&=65535u;nt&=65535u;
    if(!n||!nt||points!=3*nt || !heap(index,points*2))return false;
    /* The LE exporter clones NiGeometry::m_spModelData. FOD is a morph
     * work array and may differ from the actual visible vertex stream. */
    EceHeadPart part={.model_data=q.data,.vertices=n};
    if(!positions(&part,scope.tid,&xyz))return false;
    size_t bytes=n*12u+points*2u;
    if(!heap(xyz,n*12u) || bytes>ECE_HEAD_EXPORT_LIMIT-*used ||
       !export_string(m.path,out->model,sizeof out->model)||!export_string(m.name,out->name,sizeof out->name)||
       !scope.read(scope.context,q.geometry+0x20,out->local,sizeof out->local))return false;
    *used+=bytes;out->is_face=m.type==1;out->vertices=n;out->triangles=nt;
    out->xyz=malloc(n*12u);out->indices=malloc(points*2u);
    if(!out->xyz||!out->indices)return false;
    if(!scope.read(scope.context,xyz,out->xyz,n*12u)||!scope.read(scope.context,index,out->indices,points*2u))return false;
    uint32_t normals,flags;
    if(!word(q.data,0x24,&normals)||!word(q.data,0xc,&flags))return false;
    if(normals) {
        unsigned arrays=((flags>>16)&4096)?3:1;
        size_t length=n*12u*arrays;
        if(length>ECE_HEAD_EXPORT_LIMIT-*used || !heap(normals,length))return false;
        *used+=length;out->normals=malloc(length);
        if(!out->normals||!scope.read(scope.context,normals,out->normals,length))return false;
        out->normal_arrays=arrays;
    }
    /* On the ordinary LE lighting property the eight/nine active texture
     * slots are the actual BSShaderTextureSet, including game-selected
     * HDPT overrides. Runtime FaceGen masks can be GPU-only textures. */
    uint32_t prop,material,tex,vt;
    if(!word(q.geometry,0xac,&prop))return false;
    if(prop){
        if(!same(prop,0,0x1153680)||!word(prop,0x3c,&material)||!word(material,0,&vt)||
           !word(material,0x50,&tex))return false;
        if(tex){
            if(!same(tex,0,0x108e544))return false;
            out->has_textures=true;
            for(unsigned j=0;j<9;++j){uint32_t t;
                if(!word(tex,8+4*j,&t))return false;
                if(t){unsigned length;if(!path_length(t,&length)||length>=sizeof out->textures[j])return false;
                    if(!scope.read(scope.context,t,out->textures[j],length+1))return false;}
            }
        }
        if(vt==0x1154204 || vt==0x115423c) {
            out->tint_kind=vt==0x1154204 ? 5 : 6;
            if(!scope.read(scope.context,material+0x70,out->tint,sizeof out->tint))return false;
        }
    }
    (void)npc;
    return true;
}
static bool export_roster(ExportScene *s,uint32_t face,uint32_t list,unsigned count){
    for(unsigned i=0;i<count;++i){uint32_t part;if(!word(list,i*4,&part)||!export_models(s,part,0))return false;}
    return export_tree(s,face,0,0)&&s->shapes_count>0;
}
int ece_geometry_export_head(CPU *cpu,uint32_t face,uint32_t npc,uint32_t list,unsigned count,
                             EceNoseRead read,void *ctx,EceHeadExportMesh *out){
    if(!cpu||rt_current_cpu()!=cpu||!MEM||scope.owner||!read||!out||out->count||!count||count>ECE_HEAD_EXPORT_PARTS)return EBUSY;
    EceGeometryLease guard={0};
    scope.owner=&guard;scope.busy=true;scope.cpu=cpu;scope.memory=MEM;scope.teb=cpu->fs_base;scope.sp=cpu->r[4];scope.read=read;scope.context=ctx;
    ExportScene scene={0};
    bool valid=word(scope.teb,0x24,&scope.tid)&&scope.tid&&stack()&&imports()&&hold(face,FACE,true)
        &&export_roster(&scene,face,list,count);
    unsigned faces=0;
    for(unsigned i=0;valid&&i<scene.shapes_count;++i){
        ExportShape *q=&scene.shapes[i];valid=hold(q->geometry,SHAPE,true)&&hold(q->data,DATA,true);
        faces+=scene.models[q->model].type==1;
    }
    valid=valid&&faces==1;
    uint32_t sorted[ECE_HEAD_EXPORT_PARTS];
    for(unsigned i=0;valid&&i<scene.shapes_count;++i){
        uint32_t lock=scene.shapes[i].data+0x30;unsigned j=i;
        while(j&&sorted[j-1]>lock){sorted[j]=sorted[j-1];--j;}sorted[j]=lock;
    }
    bool busy=false;
    for(unsigned i=0;valid&&i<scene.shapes_count;++i){uint32_t lock=sorted[i];
        if(i && lock==sorted[i-1])continue;
        if(!same(lock,0,0)||!same(lock,4,0)||!(uint8_t)lock_call(TRY_WRITE,lock)){valid=false;busy=true;break;}
        scope.locked[scope.count_locked++]=lock;
    }
    size_t bytes=0;
    for(unsigned i=0;valid&&i<scene.shapes_count;++i){ExportShape q=scene.shapes[i];
        EceHeadExportShape *shape=&out->shapes[out->count++];valid=export_coords(q,scene.models[q.model],npc,shape,&bytes);
    }
    unlock_all();
    if(valid){ExportScene after={0};valid=export_roster(&after,face,list,count)&&after.models_count==scene.models_count&&
        after.shapes_count==scene.shapes_count&&!memcmp(after.models,scene.models,scene.models_count*sizeof(ExportModel));
        for(unsigned i=0;valid&&i<scene.shapes_count;++i)
            valid=after.shapes[i].data==scene.shapes[i].data&&after.shapes[i].geometry==scene.shapes[i].geometry&&after.shapes[i].model==scene.shapes[i].model;
    }
    drop();
    return valid?0:busy?EBUSY:ENOTSUP;
}
