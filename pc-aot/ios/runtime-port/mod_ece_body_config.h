/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "ece_quest_face.h"
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Compile the finite expression vocabulary of the installed Classic 1.59
 * skeleton assignments once at launch. No mod code or script is executed. */
enum { ECE_BONE_MAX=256, ECE_RULE_MAX=1536, ECE_FIELD_MAX=224, ECE_NAME_BYTES=48 };
typedef struct { uint64_t word[ECE_BONE_MAX/64]; } EceBits;
static inline void ece_set_bit(EceBits *b,unsigned i) { b->word[i/64] |= UINT64_C(1)<<(i%64); }
static inline bool ece_bit(EceBits b,unsigned i) { return (b.word[i/64]>>(i%64))&1; }
static inline bool ece_bits_cover(EceBits b,EceBits need) {
    for (unsigned i=0;i<ECE_BONE_MAX/64;++i) if ((b.word[i]&need.word[i])!=need.word[i]) return false;
    return true;
}
typedef struct { uint16_t bone; uint8_t expr; bool position; float xyz[3]; } EceBodyRule;
typedef struct {
    char label[ECE_NAME_BYTES];
    unsigned id, first, count, sex_mask, group;
    EceBits required;
    int minimum, maximum;
} EceBodyField;
typedef struct {
    unsigned bones, rules, fields;
    char name[ECE_BONE_MAX][ECE_NAME_BYTES];
    uint16_t name_index[512]; /* index + 1 */
    EceBodyRule rule[ECE_RULE_MAX];
    EceBodyField field[ECE_FIELD_MAX];
} EceBodyConfig;
typedef struct { float xyz[3], scale; bool pos, size; } EceConfiguredBone;
static inline char *ece_strip(char *s) {
    while (isspace((unsigned char)*s)) ++s;
    char *e=s+strlen(s);
    while(e>s && isspace((unsigned char)e[-1])) --e;
    *e=0; return s;
}
static inline unsigned ece_bone_hash(const char *name) {
    uint32_t h=2166136261u;
    for (;*name;++name) h=(h^(unsigned char)*name)*16777619u;
    return h & 511u;
}
static inline int ece_bone_lookup(const EceBodyConfig *c,const char *name) {
    unsigned h=ece_bone_hash(name);
    while(c->name_index[h]) {
        int i=c->name_index[h]-1;
        if (!strcmp(name,c->name[i])) return i;
        h=(h+1)&511;
    }
    return -1;
}
static inline int ece_bone_add(EceBodyConfig *c,const char *name) {
    int found=ece_bone_lookup(c,name);
    if (found>=0) return found;
    if (!*name || strlen(name)>=ECE_NAME_BYTES || c->bones>=ECE_BONE_MAX) return -1;
    unsigned h=ece_bone_hash(name);
    while(c->name_index[h]) h=(h+1)&511;
    unsigned i=c->bones++;
    strcpy(c->name[i],name); c->name_index[h]=(uint16_t)(i+1); return (int)i;
}
static inline int ece_expression(const char *s) {
    static const char *const text[]={"x","1","-x","(1/x)","(x*0.8517)","((x-1)*0.2+1)",
        "(x):(1):(x<1)","(x):((1)):(x<1)","(120.5/(29.1*x+91.4))","(-x/(x+1))",
        "(1/x):(10):(x>0.1)","(x):(0.1):(x>0.1)",
        "(68.9113/(x^3*9.7+x^2*59.2113)):(68.9113/(x^2*9.7+x*59.2113)):(x<1)",
        "(x^2*125/(x^3*9.7+x^2*59.2113+56.0887)):(x*125/(x^2*9.7+x*59.2113+56.0887)):(x<1)"};
    char compact[192]; size_t n=0;
    for (;*s;++s) if (!isspace((unsigned char)*s)) {
        if (n+1>=sizeof compact) return -1;
        compact[n++]=*s;
    }
    compact[n]=0;
    for(unsigned i=0;i<sizeof text/sizeof *text;++i) if (!strcmp(compact,text[i])) return (int)i;
    return -1;
}
static inline float ece_eval(unsigned key,float x) {
    switch(key) {
    case 0:return x;
    case 1:return 1;
    case 2:return -x;
    case 3:return 1.f/x;
    case 4:return x*.8517f;
    case 5:return (x-1)*.2f+1;
    case 6:case 7:return x<1 ? x:1;
    case 8:return 120.5f/(29.1f*x+91.4f);
    case 9:return -x/(x+1);
    case 10:return x>.1f ? 1.f/x:10;
    case 11:return x>.1f ? x:.1f;
    case 12:case 13: {
        float y=x*x*9.7f+x*59.2113f;
        if (x<1) y*=x;
        return key==12 ? 68.9113f/y : 125*(x<1 ? x*x:x)/(y+56.0887f);
    }
    default:return NAN;
    }
}
static inline bool ece_float(const char *p,float *value) {
    char *end;
    float v=strtof(p,&end);
    if (end==p || *end || !isfinite(v) || fabsf(v)>1000) return false;
    *value=v;return true;
}
static inline bool ece_config_rule(EceBodyConfig *c,EceBodyField *field,const char *name,
                                   int expr,bool position,char *axis[3]) {
    if (!strcmp(name,"Dummy")) return true;
    int bone=ece_bone_add(c,name);
    if (expr<0 || bone<0 || c->rules>=ECE_RULE_MAX) return false;
    EceBodyRule rule={.bone=(uint16_t)bone,.expr=(uint8_t)expr,.position=position};
    for(unsigned i=0;position && i<3;++i) if (!ece_float(axis[i],&rule.xyz[i])) return false;
    c->rule[c->rules++]=rule;
    ++field->count;
    /* Attachment markers may be absent until an item is equipped. Enforce
     * complete joints except for these secondary equipment compensation rules. */
    bool equipment=!strncmp(name,"Weapon",6) || !strcmp(name,"QUIVER") || !strcmp(name,"SHIELD") || !strcmp(name,"WEAPON");
    if (!equipment || field->count==1) ece_set_bit(&field->required,(unsigned)bone);
    return true;
}
static inline bool ece_parse_field(EceBodyConfig *c,char *line) {
    char *token[160];unsigned n=0;
    for(char *p=line;p;) {
        if (n==160) return false;
        char *next=strchr(p,',');
        if (next) *next++=0;
        token[n++]=ece_strip(p);p=next;
    }
    while(n && !token[n-1][0]) --n;
    if(n<5 || token[0][0]!='$') return true;
    char *tail;
    unsigned long type=strtoul(token[2],&tail,10);
    if (*tail || (type%100!=2 && type%100!=3)) return true;
    unsigned long id=strtoul(token[1],&tail,10);
    int limit=id<=UINT16_MAX ? ece_body_limit((unsigned)id):0;
    float range;
    if (*tail || type>203 || !limit || !ece_float(token[4],&range) ||
        fabsf(range*100-limit)>.001f || strlen(token[0])>=ECE_NAME_BYTES) return false;
    unsigned mask=type>=200 ? 3:type>=100 ? 1:2;
    /* Some fields are listed again under a second UI category. */
    for(unsigned i=0;i<c->fields;++i)
        if(c->field[i].id==id && c->field[i].sex_mask==mask) return true;
    if (c->fields>=ECE_FIELD_MAX) return false;
    EceBodyField f={.id=(unsigned)id,.sex_mask=mask,.first=c->rules};
    strcpy(f.label,token[0]);
    bool position=type%100==3;
    unsigned i=position?8:5;
    if(n<i || !ece_config_rule(c,&f,token[3],0,position,token+5)) return false;
    while (i<n) {
        const char *name=token[i++];
        position=*name=='+';
        if (position) ++name;
        if (n-i<(position?4u:1u)) return false;
        int expr=ece_expression(token[i++]);
        if (!ece_config_rule(c,&f,name,expr,position,token+i)) return false;
        i+=position?3:0;
    }
    if (!f.count) return false;
    c->field[c->fields++]=f;
    return true;
}
static inline bool ece_position_finite(const EceBodyConfig *c,const EceBodyField *f,int hundredths) {
    float delta=hundredths/100.f;
    for (unsigned i=0;i<f->count;++i) {
        const EceBodyRule *r=&c->rule[f->first+i];
        float v=ece_eval(r->expr,r->position?delta:1.f+delta);
        if (!isfinite(v) || (!r->position && v<=0)) return false;
    }
    return true;
}
static inline void ece_body_config_range(EceBodyConfig *c,unsigned factor) {
    for(unsigned i=0;i<c->fields;++i) {
        EceBodyField *f=&c->field[i];
        int limit=(int)factor*ece_body_limit(f->id);
        f->minimum=f->maximum=0;
        while(f->maximum<limit && ece_position_finite(c,f,f->maximum+1)) ++f->maximum;
        while(-f->minimum<limit && ece_position_finite(c,f,f->minimum-1)) --f->minimum;
    }
}
static inline EceBodyConfig *ece_body_config_parse(const uint8_t *data,size_t n) {
    if (!data || n==0 || n>256*1024 || memchr(data,0,n)) return NULL;
    char *buffer=malloc(n+1);
    EceBodyConfig *c=calloc(1,sizeof *c);
    if (!c || !buffer) {free(c);free(buffer);return NULL;}
    memcpy(buffer,data,n);buffer[n]=0;
    unsigned group=0;
    for(char *p=buffer;p;) {
        char *next=strchr(p,'\n');
        if(next) *next++=0;
        p=ece_strip(p);
        if (*p=='[') {
            group=!strcmp(p,"[$RANs_Arms]")?1u:!strcmp(p,"[$RANs_Breast]")?2u:
                  !strcmp(p,"[$RANs_Butt]")?3u:!strcmp(p,"[$RANs_Weapon]")?4u:0u;
        } else if (*p=='$') {
            unsigned prior=c->fields;
            if(!ece_parse_field(c,p)) {free(c);c=NULL;break;}
            if(c->fields>prior) c->field[prior].group=group;
        }
        p=next;
    }
    free(buffer);
    if(c && !c->fields) {free(c);c=NULL;}
    if(c) ece_body_config_range(c,1);
    return c;
}
static inline bool ece_body_delta(const EceBodySliders *s,unsigned id,float *value,bool *ambiguous) {
    int extra=ece_body_extra_index(id);
    if(extra>=0) {
        *ambiguous=s->extra.state[extra]==2;
        *value=s->extra.value[extra];return s->extra.state[extra]==1;
    }
    unsigned i=id-ECE_BODY_FIRST_ID;
    *ambiguous=(s->unsupported & (1u<<i))!=0;
    *value=s->delta[i];return (s->present & (1u<<i))!=0;
}
static inline void ece_body_config_pose(const EceBodyConfig *c,const EceBodySliders *s,EceBits seen,
                                        unsigned sex,EceBits *available,EceConfiguredBone out[ECE_BONE_MAX]) {
    *available=(EceBits){0};
    for(unsigned j=0;j<c->bones;++j) out[j]=(EceConfiguredBone){.scale=1};
    for(unsigned i=0;i<c->fields;++i) {
        const EceBodyField *f=&c->field[i];
        if (!(f->sex_mask&(1u<<sex)) || !ece_bits_cover(seen,f->required)) continue;
        float d=0;bool ambiguous=false;
        bool has=ece_body_delta(s,f->id,&d,&ambiguous);
        if(ambiguous || d<(float)f->minimum/100.f || d>(float)f->maximum/100.f) continue;
        ece_set_bit(available,i);
        if(!has) continue;
        for(unsigned r=0;r<f->count;++r) {
            const EceBodyRule *a=&c->rule[f->first+r];
            float v=ece_eval(a->expr,a->position?d:1.f+d);
            EceConfiguredBone *b=&out[a->bone];
            if(a->position) {
                b->pos=true;
                for(unsigned j=0;j<3;++j) b->xyz[j]+=v*a->xyz[j];
            } else {b->size=true;b->scale*=v;}
        }
    }
}
