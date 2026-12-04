/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_sculpt.h"
#include "ece_tri_file.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *read_file(const char *path,size_t *size) {
    FILE *f=fopen(path,"rb");
    assert(f && !fseek(f,0,SEEK_END));
    long n=ftell(f); assert(n>0 && n<8*1024*1024);
    rewind(f);
    uint8_t *p=malloc((size_t)n); assert(p && fread(p,1,(size_t)n,f)==(size_t)n);
    fclose(f); *size=(size_t)n; return p;
}
static void local(void) {
    EceSculptMap map={.count=5,.mirror={2,-1,0,-1,-1}};
    const float xyz[]={0,0,0, 0,0,0, 2,0,0, 1,0,0, 0.5f,0,0};
    EceSculptStroke stroke;
    EceSlotVertices before={.picker=4,.version_two=true},after;
    before.offset[0]=(EceVertexOffset){true,42,1,-3};
    assert(ece_sculpt_stroke(&map,xyz,15,0,0,ECE_SCULPT_CUBIC,true,&stroke) && stroke.count==3);
    ece_sculpt_apply(&stroke,&before,0,110,&after);
    assert(after.offset[0].x==127 && after.offset[1].x==110 && after.offset[2].x==-110);
    assert(after.picker==4 && after.offset[0].z==-3 && !after.offset[3].present);
    ece_sculpt_apply(&stroke,&before,0,0,&after);
    assert(!memcmp(&before,&after,sizeof before));
    assert(ece_sculpt_stroke(&map,xyz,15,0,10,ECE_SCULPT_FLAT,true,&stroke));
    ece_sculpt_apply(&stroke,&before,0,25,&after);
    assert(after.offset[3].x==25); /* direct tie wins; no double move */
    assert(ece_sculpt_stroke(&map,xyz,15,2,0,ECE_SCULPT_LINEAR,true,&stroke) && stroke.count==1);
    EceSlotVertices saved={.version_two=true,.vertex_num=898},change;
    EceSculptMap small={.count=3,.mirror={-1,-1,-1}};
    assert(ece_sculpt_stroke(&small,xyz,9,0,0,ECE_SCULPT_LINEAR,false,&stroke));
    ece_sculpt_apply(&stroke,&saved,1,61,&change);
    const char src[]="# CharacterMakingExtender face data\n# version: 2.0\n# 'uniqueID, value' pair\n-800,898\n800,0\n51,0.5700\n";
    size_t size=0;
    assert(ece_slot_vertices_edit(src,sizeof src-1,ECE_VERTEX_MODEL_MALE,change.offset,NULL,0,&size)==ECE_VERTEX_OK);
    char *copy=malloc(size+1);assert(copy);
    assert(ece_slot_vertices_edit(src,sizeof src-1,ECE_VERTEX_MODEL_MALE,change.offset,copy,size,&size)==ECE_VERTEX_OK);
    copy[size]=0;
    EceSlotVertices read={0};assert(strstr(copy,"51,0.5700") && ece_slot_vertices(copy,size,&read)==ECE_VERTEX_OK);
    assert(read.offset[0].y==61 && read.offset[1].y==61 && !read.offset[2].present);
    free(copy);
}
int main(int argc,char **argv) {
    if (argc==1) { local(); return 0; }
    assert(argc==4);
    size_t n,t;
    uint8_t *table=read_file(argv[1],&t);
    EceSculptMap map[2];
    float xyz[2][3*996];
    for (unsigned sex=0;sex<=1;++sex) {
        unsigned model=sex?996:898;
        uint8_t *bytes=read_file(argv[sex+2],&n);
        EceTriFile tri;
        assert(ece_tri_open_source(bytes,n,&tri)==ECE_TRI_OK && tri.vertices==model);
        assert(ece_sculpt_map(table,t,(EceVertexModel)model,&map[sex]));
        for (unsigned j=0;j<3*model;++j) xyz[sex][j]=ece_tri_float(tri.base+4*j);
        free(bytes);
    }
    free(table);
    unsigned sex,id,area,mode,mirror,axis;int delta;
    EceSlotVertices base={0},after;
    EceSculptStroke stroke;
    while (scanf("%u%u%u%u%u%u%d",&sex,&id,&area,&mode,&mirror,&axis,&delta)==7) {
        assert(sex<=1 && ece_sculpt_stroke(&map[sex],xyz[sex],3*(sex?996:898),id,area,mode,mirror,&stroke));
        ece_sculpt_apply(&stroke,&base,axis,delta,&after);
        for (unsigned i=0;i<map[sex].count;++i) {
            const EceVertexOffset v=after.offset[i];
            int value=axis==0?v.x:axis==1?v.y:v.z;
            if (value) printf("%u:%d ",i,value);
        }
        puts("");
    }
    return 0;
}
