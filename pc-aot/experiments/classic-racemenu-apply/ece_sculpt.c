/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_sculpt.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

bool ece_sculpt_map(const uint8_t *p,size_t length,EceVertexModel model,EceSculptMap *out) {
    if (!out || !p || !length || length>256u*1024u ||
        (model!=ECE_VERTEX_MODEL_FEMALE && model!=ECE_VERTEX_MODEL_MALE)) return false;
    unsigned count=model==ECE_VERTEX_MODEL_FEMALE ? ECE_VERTEX_FEMALE_EDITABLE : ECE_VERTEX_IDS;
    const char *section=model==ECE_VERTEX_MODEL_FEMALE ? "[MainModel]" : "[MainModel_M]";
    const uint8_t *end=p+length;
    unsigned read=0;
    bool active=false;
    unsigned declared=0;
    EceSculptMap map={.count=count};
    for (unsigned i=0;i<count;++i) map.mirror[i]=-2;
    while (p<end) {
        const uint8_t *nl=memchr(p,'\n',(size_t)(end-p));
        const uint8_t *last=nl?nl:end;
        while (last>p && (last[-1]=='\r' || last[-1]==' ' || last[-1]=='\t')) --last;
        while (p<last && (*p==' ' || *p=='\t')) ++p;
        size_t n=(size_t)(last-p);
        if (n && *p=='[') {
            if (active) break;
            active=n==strlen(section) && !memcmp(p,section,n);
        } else if (active && n && *p!='#' && *p!=';') {
            char line[192];
            if (n>=sizeof line || memchr(p,0,n)) return false;
            memcpy(line,p,n);line[n]=0;
            if (*p>='0' && *p<='9') {
                char *comma,*after;
                long id=strtol(line,&comma,10);
                if (*comma!=',' || id<0 || (unsigned long)id>=count || map.mirror[id]!=-2) return false;
                long partner=strtol(comma+1,&after,10);
                if (after==comma+1 || *after!=',' || partner < -1 || partner >= (long)count) return false;
                map.mirror[id]=(int16_t)partner;
                ++read;
            } else if (!strncmp(line,"VertexNum",9)) {
                char *eq=strchr(line,'='),*after;
                if (!eq || declared) return false;
                long value=strtol(eq+1,&after,10);
                if (after==eq+1 || *after || value!=model) return false;
                declared=(unsigned)value;
            }
        }
        p=nl?nl+1:end;
    }
    if (declared!=model || read!=count) return false;
    *out=map;
    return true;
}

static double influence(const float *center,const float *p,double radius,EceSculptFalloff mode) {
    double x=(double)p[0]-center[0],y=(double)p[1]-center[1],z=(double)p[2]-center[2];
    double d2=x*x+y*y+z*z;
    if (d2>radius*radius) return 0;
    if (d2==0 || mode==ECE_SCULPT_FLAT) return 1;
    double d=sqrt(d2)/radius;
    if (mode==ECE_SCULPT_LINEAR) return 1-d;
    return 1+(2*d-3)*d*d;
}

bool ece_sculpt_stroke(const EceSculptMap *map,const float *xyz,size_t components,unsigned selected,
                       unsigned area,EceSculptFalloff mode,bool mirror,EceSculptStroke *out) {
    if (!map || !xyz || !out || !map->count || map->count>ECE_VERTEX_IDS || selected>=map->count ||
        components<3u*map->count || area>ECE_SCULPT_MAX_AREA || (unsigned)mode>ECE_SCULPT_FLAT) return false;
    for (unsigned i=0;i<3u*map->count;++i) if (!isfinite(xyz[i])) return false;
    const float *center=xyz+3u*selected,*other=NULL;
    int partner=map->mirror[selected];
    /* LE GetVertexInArea tests partner > 0 (including its special case for ID zero). */
    if (mirror && partner>0 && (unsigned)partner<map->count) other=xyz+3u*partner;
    double radius=((double)area/100.0)*4.0*4.0;
    unsigned n=0;
    for (unsigned i=0;i<map->count;++i) {
        const float *v=xyz+3u*i;
        double direct=influence(center,v,radius,mode);
        double reflected=other ? influence(other,v,radius,mode) : 0;
        double w=reflected>direct ? reflected : direct;
        if (w<=0) continue;
        out->hits[n].id=(uint16_t)i;
        out->hits[n].weight=fmin(1,w);
        out->hits[n].mirrored=reflected>direct;
        ++n;
    }
    out->count=n;
    return n!=0;
}

void ece_sculpt_apply(const EceSculptStroke *stroke,const EceSlotVertices *original,
                      unsigned axis,int delta,EceSlotVertices *draft) {
    if (!stroke || !original || !draft || original==draft || axis>2 || delta < -254 || delta>254) return;
    if (stroke->count>ECE_VERTEX_IDS) return;
    for (unsigned k=0;k<stroke->count;++k) {
        double w=stroke->hits[k].weight;
        if (stroke->hits[k].id>=ECE_VERTEX_IDS || !isfinite(w) || w<=0 || w>1) return;
    }
    *draft=*original;
    for (unsigned k=0;k<stroke->count;++k) {
        unsigned id=stroke->hits[k].id;
        EceVertexOffset *v=&draft->offset[id];
        int8_t *coord=axis==0 ? &v->x : axis==1 ? &v->y : &v->z;
        double weight=stroke->hits[k].weight;
        if (!axis && stroke->hits[k].mirrored) weight=-weight;
        int value=*coord+(int)(delta*weight); /* LE truncates weighted hundredths toward zero. */
        *coord=(int8_t)(value < -127 ? -127 : value > 127 ? 127 : value);
        v->present=v->present || v->x || v->y || v->z;
    }
}
