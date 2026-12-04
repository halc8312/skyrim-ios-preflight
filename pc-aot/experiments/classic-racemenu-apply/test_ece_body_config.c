/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_body_config.h"
#include <assert.h>
#include <stdio.h>

static const char sample[]=
    "$CME_Arms,1300,202,Dummy,0.1,Arm,x,Hand,(1/x)\n"
    "$CME_Move,1342,202,Dummy,1,+Helper,x,-2,3,0\n";
static void test_tables(const EceBodyConfig *c) {
    EceConfiguredBone output[ECE_BONE_MAX];
    EceBits seen={0},active={0};
    EceBodySliders sliders={0};
    for(unsigned i=0;i<c->bones;++i) ece_set_bit(&seen,i);
    for(unsigned sex=0;sex<=1;++sex) {
        for(unsigned f=0;f<c->fields;++f) {
            const EceBodyField *field=&c->field[f];
            if (!(field->sex_mask & (1u<<sex))) continue;
            for (int sign=-1;sign<=1;++sign) {
                memset(&sliders,0,sizeof sliders);
                unsigned id=field->id;int e=ece_body_extra_index(id);
                float v=sign<0 ? field->minimum/100.f : sign>0 ? field->maximum/100.f : 0.f;
                if(e>=0) {sliders.extra.state[e]=1; sliders.extra.value[e]=v; ++sliders.extra.count;}
                else {sliders.present=1u<<(id-902);sliders.delta[id-902]=v;}
                ece_body_config_pose(c,&sliders,seen,sex,&active,output);
                assert(ece_bit(active,f));
                for(unsigned j=0;j<c->bones;++j) {
                    assert(isfinite(output[j].scale) && output[j].scale>0);
                    for(unsigned k=0;k<3;++k) assert(isfinite(output[j].xyz[k]));
                }
            }
        }
    }
}
int main(int argc,char **argv) {
    EceBodyConfig *c=ece_body_config_parse((const uint8_t*)sample,sizeof sample-1);
    assert(c && c->fields==2 && c->rules==3 && c->bones==3);
    EceBodySliders sliders={0};int idx=ece_body_extra_index(1342);assert(idx>=0);
    sliders.extra.state[idx]=1;sliders.extra.value[idx]=.5f;sliders.extra.count=1;
    EceConfiguredBone output[ECE_BONE_MAX];EceBits seen={0},available;
    int helper=ece_bone_lookup(c,"Helper");assert(helper>=0);
    ece_set_bit(&seen,(unsigned)helper);
    ece_body_config_pose(c,&sliders,seen,1,&available,output);
    assert(!ece_bit(available,0) && ece_bit(available,1));
    assert(output[helper].pos && output[helper].xyz[0]==-1 && output[helper].xyz[1]==1.5f);
    test_tables(c);free(c);
    const char ambiguous[]="version,2,1342,0.5,1342,0.8,99998,0";
    char *out=NULL;size_t length=0;
    assert(ece_quest_face_replace_body(ambiguous,sizeof ambiguous-1,1342,-10,&out,&length)==ECE_VERTEX_UNSUPPORTED && !out);
    for(int i=1;i<argc;++i) {
        FILE *f=fopen(argv[i],"rb");assert(f && !fseek(f,0,SEEK_END));
        long n=ftell(f);assert(n>0 && n<256*1024 && !fseek(f,0,SEEK_SET));
        uint8_t *data=malloc((size_t)n);assert(data && fread(data,1,n,f)==(size_t)n);fclose(f);
        c=ece_body_config_parse(data,(size_t)n);free(data);
        if(strstr(argv[i],"unSupportedRaces")) assert(c && c->fields==6);
        else assert(c && c->fields==182 && c->bones==191 && c->rules==530);
        test_tables(c);ece_body_config_range(c,2);test_tables(c);free(c);
    }
    return 0;
}
