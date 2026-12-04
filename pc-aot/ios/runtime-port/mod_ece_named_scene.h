/* SPDX-License-Identifier: GPL-3.0-only */
/* Player-owned multipart FaceGen operation. One retained snapshot establishes
 * all of the affected attached parts before the first stock write. */

typedef struct {
    uint64_t serial;
    float value[ECE_NAMED_COUNT];
    float last[3*ECE_VERTEX_MODEL_FEMALE];
    bool verified;
} NamedPartState;
static NamedPartState named_state[ECE_HEAD_PART_LIMIT];
static void named_sculpt_done(uint64_t serial,const float *before,const float *after,unsigned n) {
    for (unsigned i=0;i<ECE_HEAD_PART_LIMIT;++i) if (serial==named_state[i].serial &&
        named_state[i].verified && !memcmp(before,named_state[i].last,3*n*sizeof(float))) {
        memcpy(named_state[i].last,after,3*n*sizeof(float));
        break;
    }
}
typedef struct {
    EceHeadPart part;
    EceGeometryModel model;
    SkyrimEcePart kind;
    uint64_t serial;
    EceNamedPair *pairs;
    NamedPartState *state;
    unsigned entry,side;
    SkyrimEceVertexTarget target;
    float scale,next;
    const uint8_t *triples;
    float *before,*after;
    bool change,consumed;
} NamedPart;
typedef struct { bool checked; EceNamedPair *pairs; void *storage; } NamedPartAssets;
/* The game-thread executor serializes these banks. Read and hash files only
 * after releasing all stock leases, then retry on the next scene update. */
static NamedPartAssets auxiliary[3][2][SKYRIM_ECE_PART_COUNT];

static unsigned named_group(const NamedWorld *w) {
    return w->bank->group;
}
static bool part_kind(uint32_t path,SkyrimEcePart *kind) {
    char text[SKYRIM_ECE_PART_PATH_LIMIT];
    if (!read_guest(NULL,path,text,sizeof text)) return false;
    size_t n=strnlen(text,sizeof text);
    if (!n || n==sizeof text) return false;
    *kind=skyrim_ece_profile_part(text,n,text[0]=='a' || text[0]=='A');
    return true;
}
static uint64_t named_birth(const NamedPart *p,bool *used) {
    uint64_t serial=0;
    pthread_mutex_lock(&fod_lock);
    for (unsigned k=0;k<ECE_FOD_HISTORY;++k) {
        const EceFod f=fod[k];
        if (!match_fod(f,p->part.geometry,p->part.model_data,p->model.extra,p->model.extra_positions)) continue;
        fod[k].player_owned=true;
        serial=f.serial; *used=f.named_used;
        break;
    }
    pthread_mutex_unlock(&fod_lock);
    return serial;
}
static void named_resources(unsigned group,bool female,bool needed[SKYRIM_ECE_PART_COUNT]) {
    for (unsigned k=1;k<SKYRIM_ECE_PART_COUNT;++k) {
        if (!needed[k]) continue;
        NamedPartAssets *a=&auxiliary[group-SKYRIM_ECE_REFERENCE_HUMAN][female][k];
        if (a->checked) continue;
        a->checked=true;
        a->pairs=calloc(ECE_NAMED_COUNT,sizeof *a->pairs);
        if (a->pairs && !skyrim_ece_named_part(group,female,(SkyrimEcePart)k,launch.data_fd,launch.hash,a->pairs,&a->storage)) {
            free(a->pairs);
            a->pairs=NULL;
        }
    }
}

static bool collect_named(CPU *c,NamedWorld *w,EceGeometryLease *g,NamedPart *parts,unsigned *count,bool *needed) {
    unsigned group=named_group(w),heads=0;
    bool load=false,used_states[ECE_HEAD_PART_LIMIT]={0};
    for (unsigned k=0;k<g->layout.count;++k) {
        EceHeadPart part=g->layout.parts[k];
        EceGeometryModel model=g->models[k];
        SkyrimEcePart kind;
        if (!part_kind(part.tri_path,&kind)) return false;
        uint32_t form;
        if (!w32(part.part,0xc,&form)) return false;
        bool head=form==w->identity.head;
        if (head) {
            ++heads;
            if (!expected_head_model(part.part,form,w->identity.sex!=0) || part.vertices!=w->identity.n ||
                kind!=(w->identity.sex?SKYRIM_ECE_PART_HEAD:SKYRIM_ECE_PART_MALE_HEAD)) return false;
        }
        if (!kind) continue; /* no exact target in the authenticated authored assignment */
        if (!part.vertices || part.vertices>ECE_VERTEX_MODEL_FEMALE || !model.extra || !model.extra_positions ||
            model.extra_vertices!=part.vertices || model.extra_capacity<part.vertices) return false;
        for (unsigned i=0;i<*count;++i) if (parts[i].part.geometry==part.geometry ||
            parts[i].model.extra_positions==model.extra_positions || parts[i].model.extra==model.extra) return false;
        NamedPart *p=&parts[(*count)++];
        p->kind=kind; p->part=part; p->model=model;
        if (head) p->pairs=w->bank->pairs;
        else {
            NamedPartAssets *a=&auxiliary[group-SKYRIM_ECE_REFERENCE_HUMAN][w->identity.sex][kind];
            if (!a->checked) {needed[kind]=true;load=true;}
            else if (!a->pairs) return false;
            p->pairs=a->pairs;
        }
        bool used=false;
        if (!(p->serial=named_birth(p,&used))) return false;
        for (unsigned i=0;i<ECE_HEAD_PART_LIMIT;++i) if (named_state[i].serial==p->serial) {
            p->state=&named_state[i]; used_states[i]=true; break;
        }
        if (used && !p->state) return false;
    }
    if (heads!=1 || load || !named_current(c,w)) return false;
    /* The roster may be reordered or a beard replaced on a fresh head.
     * Match serials first, then reclaim only states outside this snapshot. */
    for (unsigned k=0;k<*count;++k) if (!parts[k].state) {
        unsigned i=0;
        while (i<ECE_HEAD_PART_LIMIT && used_states[i]) ++i;
        if (i==ECE_HEAD_PART_LIMIT) return false;
        used_states[i]=true;
        NamedPartState *s=parts[k].state=&named_state[i];
        memset(s,0,sizeof *s);
        s->serial=parts[k].serial;
    }
    return true;
}
static bool all_named_current(CPU *c,const NamedWorld *w,EceGeometryLease *g,NamedPart *p,unsigned n) {
    if (!named_current(c,w) || !ece_geometry_current(g) || !ece_tri_stock_current(c)) return false;
    for (unsigned i=0;i<n;++i) {
        bool used=false;
        if (named_birth(&p[i],&used)!=p[i].serial) return false;
    }
    return true;
}
static bool plan_named(CPU *c,NamedWorld *w,EceGeometryLease *g,NamedPart *p,unsigned n,unsigned *field) {
    for (*field=0;*field<ECE_NAMED_COUNT;++*field) {
        if (w->wanted.state[*field]==2 || !w->bank->sides[*field]) continue;
        float desired=w->wanted.value[*field];
        unsigned direction=desired<0 ? 0u : 1u;
        if (desired && !(w->bank->sides[*field] & (1u<<direction))) continue;
        /* An eye morph can legitimately have no head record. A request can
         * be in the quest before its affected part is equipped. Acknowledge
         * it only when that part has participated in a verified update. */
        bool affects=false, resolved=true;
        for (unsigned i=0;i<n;++i) {
            const EceNamedPair *pair=&p[i].pairs[*field];
            float previous=p[i].state->value[*field];
            if (previous!=desired) {
                float delta=previous ? previous : desired;
                if (!(pair->known_sides & (delta<0 ? 1u : 2u))) resolved=false;
            }
            bool target=desired ? pair->triples[direction]!=NULL : pair->triples[0] || pair->triples[1];
            if (target || previous!=0) affects=true;
            if (target && p[i].state->verified && previous==desired) w->displayed[*field]=true;
        }
        if (!affects || !resolved) {
            w->displayed[*field]=false;
            continue;
        }
        for (unsigned i=0;i<n;++i) if (p[i].state->value[*field]!=w->wanted.value[*field]) goto found;
    }
    w->done=true;
    return false;
found:
    for (unsigned i=0;i<n;++i) {
        NamedPart *a=p+i;
        const EceNamedPair *pair=&a->pairs[*field];
        float old=a->state->value[*field],wanted=w->wanted.value[*field];
        if (old==wanted) continue;
        float value=old?old:wanted;
        a->change=true; a->side=value<0?0:1; a->next=old?0:wanted;
        if (!(pair->known_sides&(1u<<a->side))) return false;
        a->triples=pair->triples[a->side];
        if (!a->triples) continue;
        a->scale=pair->scale[a->side]*fabsf(value)*(old?-1.f:1.f);
        if (!isfinite(a->scale) || fabsf(a->scale)>1) return false;
        if (a->scale==0) {a->triples=NULL;continue;}
        a->entry=ece_tri_stock_lookup(c,a->part.tri_path,a->part.vertices);
        SkyrimEceVertexLifetime owner={.actor=w->actor,.base=w->base,.face=w->face};
        if (!a->entry || !vertex_record(c,g,a->part,a->model,a->entry,&owner,&a->target)) return false;
        size_t bytes=3*a->part.vertices*sizeof(float);
        a->before=malloc(2*bytes);
        if (!a->before) return false;
        a->after=a->before+3*a->part.vertices;
    }
    if (!all_named_current(c,w,g,p,n) || !ece_geometry_lock(g)) return false;
    bool ok=true;
    for (unsigned i=0;i<n && ok;++i) {
        NamedPart *a=p+i;
        size_t bytes=3*a->part.vertices*sizeof(float);
        if (!a->triples) continue;
        ok=read_guest(NULL,a->model.extra_positions,a->before,bytes) &&
            (!a->state->verified || !memcmp(a->before,a->state->last,bytes));
        for (unsigned j=0;ok && j<3u*a->part.vertices;++j) {
            int16_t d=(int16_t)ece_tri_i16(a->triples+2*j);
            a->after[j]=(float)((double)a->before[j]+(double)d*a->scale);
            ok=isfinite(a->before[j]) && isfinite(a->after[j]);
        }
    }
    if (!ece_geometry_unlock(g)) { (void)ece_nose_edit_discard(); return false; }
    return ok;
}
static bool coords_match(EceGeometryLease *g,const NamedPart *a,const float *xyz) {
    if (!ece_geometry_lock(g)) return false;
    bool ok=!memcmp(MEM+a->model.extra_positions,xyz,3*a->part.vertices*sizeof(float));
    if (!ece_geometry_unlock(g)) { (void)ece_nose_edit_discard(); return false; }
    return ok;
}
static bool write_named(CPU *c,const NamedWorld *w,EceGeometryLease *g,const SkyrimEceVertexCommit *op,
                        NamedPart *parts,unsigned n,unsigned i,bool *consumed) {
    NamedPart *p=parts+i;
    if (!all_named_current(c,w,g,parts,n) || !coords_match(g,p,p->before)) return false;
    int16_t d[3*ECE_VERTEX_MODEL_FEMALE];
    for (unsigned j=0;j<3u*p->part.vertices;++j) d[j]=(int16_t)ece_tri_i16(p->triples+2*j);
    return op->apply(c,&p->target,p->scale,d,p->part.vertices,consumed) &&
        *consumed && all_named_current(c,w,g,parts,n) && coords_match(g,p,p->after);
}
/* A rounded float addition and its negative need not cancel bit-for-bit.
 * Restore a verified partial operation using only the ordinary stock FOD
 * writer. Each bounded binary correction must make measurable progress
 * and is checked against all predicted coordinates before the next one. */
static bool restore_named(CPU *c,const NamedWorld *w,EceGeometryLease *g,const SkyrimEceVertexCommit *op,
                          NamedPart *parts,unsigned n,unsigned index) {
    NamedPart *p=parts+index;
    const unsigned components=3u*p->part.vertices;
    const size_t bytes=components*sizeof(float);
    if (!all_named_current(c,w,g,parts,n)) return false;
    if (coords_match(g,p,p->before)) return true;
    if (!coords_match(g,p,p->after)) return false;
    int16_t d[3*ECE_VERTEX_MODEL_FEMALE];
    for (unsigned step=0;step<21;++step) {
        float scale=-p->scale;
        if (!step) {
            for (unsigned j=0;j<components;++j) d[j]=(int16_t)ece_tri_i16(p->triples+2*j);
        } else {
            if (!vertex_correction(p->before,p->after,components,d,&scale)) return false;
        }
        bool changed=false;
        for (unsigned j=0;j<components;++j) {
            float expected=(float)((double)p->after[j]+(double)d[j]*scale);
            changed |= expected!=p->after[j];
            p->after[j]=expected;
        }
        bool consumed=false;
        if (!changed || !all_named_current(c,w,g,parts,n) ||
            !op->apply(c,&p->target,scale,d,p->part.vertices,&consumed) || !consumed ||
            !all_named_current(c,w,g,parts,n) || !coords_match(g,p,p->after)) return false;
        if (!memcmp(p->before,p->after,bytes)) return true;
    }
    return false;
}
static SkyrimEceVertexResult apply_named_scene(CPU *c,NamedWorld *w,const SkyrimEceVertexCommit *op) {
    EceNoseTarget target={.scope={.actor=w->actor,.base=w->base}};
    if (!ece_tri_stock_begin(c,read_guest,NULL)) return SKYRIM_ECE_VERTEX_REJECTED;
    bool match=parts(c,&target) && target.face==w->face;
    if (!ece_tri_stock_end(c) || !match || !named_current(c,w)) return SKYRIM_ECE_VERTEX_REJECTED;
    EceGeometryLease *g=&vertex_geometry;
    if (!ece_geometry_acquire(g,c,target.face,target.list,target.count,read_guest,c)) return SKYRIM_ECE_VERTEX_REJECTED;
    NamedPart p[ECE_HEAD_PART_LIMIT]={0};
    bool needed[SKYRIM_ECE_PART_COUNT]={0};
    unsigned n=0,field=0;
    SkyrimEceVertexResult result=SKYRIM_ECE_VERTEX_REJECTED;
    if (!collect_named(c,w,g,p,&n,needed) || !ece_tri_stock_begin(c,read_guest,NULL)) goto release;
    if (plan_named(c,w,g,p,n,&field)) {
        unsigned i=0;
        for (;i<n;++i) {
            if (!p[i].triples) continue;
            if (!write_named(c,w,g,op,p,n,i,&p[i].consumed)) break;
        }
        bool commit=i==n && all_named_current(c,w,g,p,n);
        if (commit) {
            pthread_mutex_lock(&fod_lock);
            for (unsigned j=0;j<n;++j) if (!find_fod_serial(p[j].serial)) commit=false;
            if (commit) for (unsigned j=0;j<n;++j) {
                if (!p[j].change) continue;
                p[j].state->value[field]=p[j].next;
                if (p[j].after) {
                    sculpt_named_done(p[j].serial,p[j].before,p[j].after,p[j].part.vertices,p[j].triples,p[j].scale);
                    memcpy(p[j].state->last,p[j].after,3*p[j].part.vertices*sizeof(float));
                    p[j].state->verified=true;
                }
                find_fod_serial(p[j].serial)->named_used=true;
            }
            pthread_mutex_unlock(&fod_lock);
        }
        if (commit) result=SKYRIM_ECE_VERTEX_VERIFIED;
        else {
            bool restored=true;
            for (unsigned j=n;j;--j) if (p[j-1].consumed) {
                if (!restore_named(c,w,g,op,p,n,j-1)) restored=false;
            }
            if (!restored) result=SKYRIM_ECE_VERTEX_UNCERTAIN;
        }
    }
    for (unsigned j=n;j;--j) if (p[j-1].entry && !ece_tri_stock_release(c,p[j-1].entry))
        result=SKYRIM_ECE_VERTEX_CLEANUP_ERROR;
    if (!ece_tri_stock_end(c)) result=SKYRIM_ECE_VERTEX_CLEANUP_ERROR;
release:
    if (!ece_geometry_release(g)) result=SKYRIM_ECE_VERTEX_CLEANUP_ERROR;
    if (result==SKYRIM_ECE_VERTEX_CLEANUP_ERROR) (void)ece_nose_edit_discard();
    for (unsigned i=0;i<n;++i) free(p[i].before);
    if (!ece_nose_edit_must_discard()) named_resources(named_group(w),w->identity.sex!=0,needed);
    return result;
}

static SkyrimEceVertexResult named_scene(CPU *c,NamedWorld *w,const SkyrimEceVertexCommit *op) {
    if (atomic_flag_test_and_set(&face_edit_running)) return SKYRIM_ECE_VERTEX_REJECTED;
    SkyrimEceVertexResult result=apply_named_scene(c,w,op);
    atomic_flag_clear(&face_edit_running);
    return result;
}
