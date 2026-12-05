/* One synchronous, explicitly selected preview. The form and NPC morph data
 * stay untouched. The host retains the model and the guest runs stock's
 * write-locked FOD update. Verification reads every resulting coordinate. */
static void edited_fod(uint32_t,uint32_t,uint32_t,uint32_t);
static bool claim_menu_fod(void *,uint32_t,uint32_t,uint32_t,uint32_t);
static void release_unused_fod(uint64_t);
typedef struct { SkyrimEceVertexCommit op; uint64_t reserved; } MenuVertex;
/* The stock writer and the two edit paths share one scoped player head. */
static atomic_flag face_edit_running=ATOMIC_FLAG_INIT;
static atomic_uint_fast64_t sculpt_serial,sculpt_seen_revision;
static uint64_t sculpt_birth(uint32_t,uint32_t,uint32_t,uint32_t);
static void named_sculpt_done(uint64_t,const float *,const float *,unsigned);
static struct { unsigned n;float baseline[3*996],after[3*996]; } sculpt_state;
static void sculpt_named_done(uint64_t serial,const float *before,const float *after,unsigned n,
                             const uint8_t *deltas,float scale) {
    if (!serial || serial!=atomic_load(&sculpt_serial) || n!=sculpt_state.n ||
        memcmp(sculpt_state.after,before,3*n*sizeof(float))) return;
    for (unsigned j=0;j<3*n;++j)
        sculpt_state.baseline[j]=(float)((double)sculpt_state.baseline[j]+(double)ece_tri_i16(deltas+2*j)*scale);
    memcpy(sculpt_state.after,after,3*n*sizeof(float));
}

static _Thread_local EceGeometryLease vertex_geometry;

typedef struct { uint32_t race,head; unsigned sex,n; } VertexIdentity;
static bool vertex_identity(uint32_t actor,uint32_t base,VertexIdentity *out) {
    uint32_t race,base_race,form;
    uint8_t sex;
    if (!w32(actor,0x130,&race) || !w32(base,0xc4,&base_race) || race!=base_race ||
        !w32(race,0xc,&form) || !field(base,0x24,&sex,1) ||
        (skyrim_ece_ygnord(form) && (!launch.ygnord || !skyrim_ece_menu_ygnord_source(read_guest,NULL,form)))) return false;
    *out=(VertexIdentity){form,skyrim_ece_race_head(form,(sex&1)!=0),sex&1,(sex&1)?996:898};
    return out->head!=0;
}

static uint64_t vertex_clock(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC,&t) || t.tv_sec<0) return 0;
    return (uint64_t)t.tv_sec*UINT64_C(1000000000)+(uint64_t)t.tv_nsec;
}

#if defined(SKYRIM_IOS_MOD_HOOKS) || defined(SKYRIM_ECE_QUEST_EDIT_TEST)
extern bool skyrim_ece_quest_edit_vertices(CPU *,const EceSlotVertices *);
extern void skyrim_ece_quest_cancel_edit(void);
typedef struct {
    SkyrimEceOwner owner;
    SkyrimVmScope vm;
    uint64_t ticket, deadline;
    unsigned attempts;
    EceSlotVertices data;
} VertexSave;
static VertexSave vertex_save;
static pthread_mutex_t vertex_save_lock=PTHREAD_MUTEX_INITIALIZER;
static atomic_bool vertex_waiting;

static void cancel_vertex_save(void) {
    pthread_mutex_lock(&vertex_save_lock);
    bool attempted=vertex_save.ticket && vertex_save.attempts;
    vertex_save.ticket=0;
    atomic_store(&vertex_waiting,false);
    pthread_mutex_unlock(&vertex_save_lock);
    if (attempted) skyrim_ece_quest_cancel_edit();
}
static bool queue_vertex_save(const EceSlotVertices *data) {
    uint64_t now=vertex_clock();
    SkyrimVmScope vm;
    if (!now || !skyrim_vm_scope_current(&vm)) return false;
    pthread_mutex_lock(&vertex_save_lock);
    bool available=!vertex_save.ticket;
    if (available) {
        vertex_save=(VertexSave){.owner=live.owner,.vm=vm,.ticket=live.op.ticket,
            .deadline=now+UINT64_C(25000000000),.data=*data};
        atomic_store(&vertex_waiting,true);
    }
    pthread_mutex_unlock(&vertex_save_lock);
    return available;
}
/* Poll from the unlocked game task-queue callback. No geometry or resource
 * locks cross the original quest dispatch or the later readback. */
static bool poll_vertex_save(CPU *cpu) {
    if (!atomic_load(&vertex_waiting)) return false;
    VertexSave request;
    pthread_mutex_lock(&vertex_save_lock);
    if (!vertex_save.ticket) {pthread_mutex_unlock(&vertex_save_lock); return false;}
    request=vertex_save;
    ++vertex_save.attempts;
    pthread_mutex_unlock(&vertex_save_lock);
    SkyrimEceView v=skyrim_ece_request_snapshot();
    SkyrimVmScope now_vm;
    uint32_t actor,base;
    uint64_t now=vertex_clock();
    VertexIdentity identity;
    bool current=now && now<request.deadline && request.attempts<1800 && v.enabled && v.menu_open &&
        !v.quarantined && v.status==SKYRIM_ECE_VERTEX_SAVING && v.serial==request.ticket &&
        v.scope.profile_generation==request.owner.scope.profile_generation &&
        v.scope.menu_generation==request.owner.scope.menu_generation &&
        skyrim_vm_scope_current(&now_vm) && now_vm.epoch==request.vm.epoch && now_vm.registry==request.vm.registry &&
        w32(0x1B2E8E4,0,&actor) && actor==request.owner.actor && w32(actor,0x24,&base) &&
        base==request.owner.base && vertex_identity(actor,base,&identity) && identity.race==v.player_race &&
        identity.sex==v.player_female && identity.n==request.data.vertex_num;
    bool stored=current && skyrim_ece_quest_edit_vertices(cpu,&request.data);
    if (current && !stored) return true;
    pthread_mutex_lock(&vertex_save_lock);
    bool same=vertex_save.ticket==request.ticket;
    if (same) {vertex_save.ticket=0;atomic_store(&vertex_waiting,false);}
    pthread_mutex_unlock(&vertex_save_lock);
    if (same) {
        if (!current && request.attempts) skyrim_ece_quest_cancel_edit();
        if (skyrim_ece_request_vertex_readback(&request.owner.scope,request.ticket,stored))
            record_end(request.ticket);
    }
    return true;
}
#else
static bool queue_vertex_save(const EceSlotVertices *data) { (void)data; return false; }
static void cancel_vertex_save(void) {}
static bool poll_vertex_save(CPU *cpu) { (void)cpu; return false; }
#endif

static bool vertex_record(CPU *c, EceGeometryLease *geometry, EceHeadPart part, EceGeometryModel m,
                          uint32_t entry, const SkyrimEceVertexLifetime *owner, SkyrimEceVertexTarget *t) {
    uint32_t tri, table, count, records, name;
    SkyrimEcePartInfo info = {0};
    if (!part.vertices || part.vertices>ECE_VERTEX_MODEL_FEMALE || !entry || !w32(entry, 0x2c, &tri) || tri != m.linked_tri ||
        !skyrim_ece_tri_part_source(c, part.tri_path, entry, tri, &info) ||
        info.vertices != part.vertices || !info.records || info.records>ECE_EXTRA_RECORDS || !w32(tri, 8, &table) ||
        !w32(table, 8, &count) || count != info.records || !w32(table, 0, &records) ||
        !w32(records, (info.records-1u)*36, &name)) return false;
    char text[sizeof "NoseType33"];
    if (!read_guest(NULL, name, text, sizeof text) || memcmp(text, "NoseType33", sizeof text) ||
        !ece_geometry_current(geometry) || !ece_tri_stock_current(c)) return false;
    *t = (SkyrimEceVertexTarget){owner->actor, owner->face, part.part,
        part.geometry, part.model_data, tri, records + (info.records-1u)*36, name};
    return true;
}

static bool vertex_coordinates(EceGeometryLease *g, uint32_t pos,unsigned n,float values[3 * 996],
                               bool compare, bool *unlock_failed) {
    if (!ece_geometry_lock(g)) return false;
    const size_t size = 3 * n * sizeof(float);
    bool ok = compare ? !memcmp(MEM + pos, values, size) : read_guest(NULL, pos, values, size);
    if (!ece_geometry_unlock(g)) { *unlock_failed = true; return false; }
    return ok;
}

/* Make the next representable bounded stock displacement toward an exact
 * binary32 target. A correction is accepted only when its predicted and
 * real game coordinates compare identically after the call. */
static bool vertex_correction(const float *wanted,const float *actual,unsigned count,int16_t *delta,float *scale) {
    double peak=0;
    for (unsigned i=0;i<count;++i) {
        if (!isfinite(wanted[i]) || !isfinite(actual[i])) return false;
        peak=fmax(peak,fabs((double)wanted[i]-actual[i]));
    }
    if (!peak) return false;
    int exponent;
    (void)frexp(peak,&exponent);
    if (exponent>15) return false;
    *scale=ldexpf(1.f,exponent<-134?-149:exponent-15);
    for (unsigned i=0;i<count;++i) {
        double q=trunc(((double)wanted[i]-actual[i])/ *scale);
        if (q < -32767 || q > 32767) return false;
        delta[i]=(int16_t)q;
    }
    return true;
}

typedef struct {
    CPU *cpu;
    EceGeometryLease *geometry;
    const SkyrimEceVertexLifetime *owner;
    const SkyrimEceVertexTarget *target;
    EceHeadPart part;
    EceGeometryModel model;
    uint64_t serial;
    bool *unlock_failed;
} SculptVisit;

static bool sculpt_current(const SculptVisit *v) {
    return v->owner->current(v->cpu,v->owner->context) && ece_geometry_current(v->geometry) &&
        ece_tri_stock_current(v->cpu) &&
        sculpt_birth(v->part.geometry,v->part.model_data,v->model.extra,v->model.extra_positions)==v->serial;
}
static bool move_sculpt(const SculptVisit *v,float *actual,const float *wanted,const EceVertexRecord *first,
                        float *last_verified,bool *consumed) {
    unsigned components=3*v->part.vertices;
    size_t bytes=components*sizeof(float);
    for (unsigned step=0;memcmp(actual,wanted,bytes);++step) {
        int16_t correction[3*996];
        const int16_t *delta;
        float scale;
        if (step>=21 || !sculpt_current(v)) return false;
        if (first && !step) { delta=first->delta; scale=first->scale; }
        else {
            if (!vertex_correction(wanted,actual,components,correction,&scale)) return false;
            delta=correction;
        }
        memcpy(last_verified,actual,bytes);
        bool changed=false;
        for (unsigned j=0;j<components;++j) {
            float next=(float)((double)actual[j]+(double)delta[j]*scale);
            changed |= actual[j]!=next;
            actual[j]=next;
        }
        if (!changed) return false;
        bool wrote=false;
        bool ok=v->owner->apply(v->cpu,v->target,scale,delta,v->part.vertices,&wrote);
        *consumed|=wrote;
        if (!ok || !wrote || !sculpt_current(v) ||
            !vertex_coordinates(v->geometry,v->model.extra_positions,v->part.vertices,actual,true,v->unlock_failed))
            return false;
    }
    return sculpt_current(v);
}
static bool visit_vertices(CPU *c, EceGeometryLease *g, const EceVertexRecord *data,
                           const SkyrimEceVertexLifetime *owner, bool *consumed, bool *unlock_failed, uint32_t *held) {
    int head = -1;
    VertexIdentity id;
    if (!vertex_identity(owner->actor,owner->base,&id)) return false;
    for (unsigned i = 0; i < g->layout.count; ++i) {
        uint32_t form;
        if (!w32(g->layout.parts[i].part, 0xc, &form)) return false;
        if (form != id.head) continue;
        if (head >= 0) return false;
        head = (int)i;
    }
    if (head < 0) return false;
    EceHeadPart p = g->layout.parts[head];
    EceGeometryModel m = g->models[head];
    if (!expected_head_model(p.part,id.head,id.sex!=0) || p.vertices != id.n ||
        !m.extra || m.extra_vertices != p.vertices ||
        m.extra_capacity < p.vertices || !m.extra_positions) return false;
    uint32_t entry = *held = ece_tri_stock_lookup(c, p.tri_path, p.vertices);
    SkyrimEceVertexTarget t;
    if (!vertex_record(c,g,p,m,entry,owner,&t)) return false;
    float before[3*996],actual[3*996],wanted[3*996];
    unsigned components=3u*p.vertices;
    size_t bytes=components*sizeof(float);
    if (!vertex_coordinates(g,m.extra_positions,p.vertices,before,false,unlock_failed) ||
        !data || data->vertices!=p.vertices || !isfinite(data->scale) || data->scale<=0 || data->scale>1 ||
        !owner->current(c,owner->context) || !ece_geometry_current(g) || !ece_tri_stock_current(c) ||
        !owner->claim_fod || !owner->claim_fod(owner->context,p.geometry,p.model_data,m.extra,m.extra_positions)) return false;
    uint64_t serial=sculpt_birth(p.geometry,p.model_data,m.extra,m.extra_positions);
    if (!serial) return false;
    bool previous=serial==atomic_load(&sculpt_serial);
    if (previous && (sculpt_state.n!=p.vertices || memcmp(sculpt_state.after,before,bytes))) return false;
    const float *baseline=previous?sculpt_state.baseline:before;
    for (unsigned j=0;j<components;++j) {
        wanted[j]=(float)((double)baseline[j]+(double)data->delta[j]*data->scale);
        if (!isfinite(wanted[j])) return false;
    }
    memcpy(actual,before,bytes);
    float last_verified[3*996];
    memcpy(last_verified,before,bytes);
    SculptVisit visit={c,g,owner,&t,p,m,serial,unlock_failed};
    if (!move_sculpt(&visit,actual,wanted,previous?NULL:data,last_verified,consumed)) {
        if (*consumed && !*unlock_failed && sculpt_current(&visit)) {
            float observed[3*996];
            if (vertex_coordinates(g,m.extra_positions,p.vertices,observed,false,unlock_failed) &&
                (!memcmp(observed,before,bytes) || !memcmp(observed,actual,bytes) || !memcmp(observed,last_verified,bytes))) {
                bool moved=false;
                if (move_sculpt(&visit,observed,before,NULL,last_verified,&moved)) *consumed=false;
            }
        }
        return false;
    }
    if (!previous) memcpy(sculpt_state.baseline,before,bytes);
    sculpt_state.n=p.vertices;
    memcpy(sculpt_state.after,wanted,bytes);
    atomic_store(&sculpt_serial,serial);
    atomic_store(&sculpt_seen_revision,skyrim_ece_quest_revision_hint());
    named_sculpt_done(serial,before,wanted,p.vertices);
    edited_fod(p.geometry,p.model_data,m.extra,m.extra_positions);
    return true;
}

static SkyrimEceVertexResult apply_owned_vertices(CPU *c,const SkyrimEceVertexLifetime *owner,
                                                           const EceVertexRecord *data) {
    if (!launch.enabled || !c || rt_current_cpu()!=c || !owner || !owner->apply || !owner->current ||
        (!data || !(data->scale>0 && data->scale<=1)) ||
        ece_nose_edit_must_discard() || !owner->current(c,owner->context))
        return SKYRIM_ECE_VERTEX_REJECTED;
    uint32_t player, base;
    VertexIdentity identity;
    if (!w32(0x1B2E8E4,0,&player) || player!=owner->actor || !w32(player,0x24,&base) || base!=owner->base ||
        !vertex_identity(player,base,&identity) || data->vertices!=identity.n ||
        !ece_tri_stock_begin(c,read_guest,NULL)) return SKYRIM_ECE_VERTEX_REJECTED;
    EceNoseTarget target={.scope={.actor=player,.base=base}};
    bool matched = parts(c,&target) && target.face==owner->face;
    if (!ece_tri_stock_end(c)) {
        if (ece_tri_stock_active()) { (void)ece_nose_edit_discard(); return SKYRIM_ECE_VERTEX_CLEANUP_ERROR; }
        return SKYRIM_ECE_VERTEX_REJECTED;
    }
    if (!matched || !owner->current(c,owner->context)) return SKYRIM_ECE_VERTEX_REJECTED;
    EceGeometryLease *g = &vertex_geometry;
    if (!ece_geometry_acquire(g,c,target.face,target.list,target.count,read_guest,c))
        return SKYRIM_ECE_VERTEX_REJECTED;
    uint32_t held = 0;
    bool consumed = false, unlock_failed = false, ok = false, clean = true;
    if (ece_tri_stock_begin(c,read_guest,NULL)) {
        if (owner->current(c,owner->context))
            ok = visit_vertices(c,g,data,owner,&consumed,&unlock_failed,&held);
        if (unlock_failed) clean = ece_geometry_release(g);
        if (clean && held && !ece_tri_stock_release(c,held)) clean=false;
        if ((!unlock_failed || clean) && !ece_tri_stock_end(c)) {
            if (ece_tri_stock_active()) clean=false;
            ok=false;
        }
    }
    if (!unlock_failed && !ece_geometry_release(g)) clean = false;
    if (!clean) { (void)ece_nose_edit_discard(); return SKYRIM_ECE_VERTEX_CLEANUP_ERROR; }
    if (ok) return SKYRIM_ECE_VERTEX_VERIFIED;
    return consumed ? SKYRIM_ECE_VERTEX_UNCERTAIN : SKYRIM_ECE_VERTEX_REJECTED;
}

SkyrimEceVertexResult skyrim_ece_live_apply_fresh_vertices(CPU *c,const SkyrimEceVertexLifetime *owner,
                                                           const EceVertexRecord *record) {
    if (atomic_flag_test_and_set(&face_edit_running)) return SKYRIM_ECE_VERTEX_REJECTED;
    SkyrimEceVertexResult result=apply_owned_vertices(c,owner,record);
    atomic_flag_clear(&face_edit_running);
    return result;
}

static bool confirmed_vertex(CPU *c, const void *ctx) {
    const MenuVertex *request=ctx;
    return check_frame(c,live.owner.menu,&request->op.anchor);
}

static bool preview_vertices(CPU *c, const SkyrimEceVertexCommit *op) {
    SkyrimEceChoice choice = live.claimed.choice;
    uint8_t *bytes = NULL; size_t n = 0;
    EceSlotVertices vertices;
    EceVertexRecord record;
    int err;
    if (choice.kind == SKYRIM_ECE_VERTEX_DRAFT) {
        bytes = skyrim_ece_request_take_vertex_draft(&live.owner,live.op.ticket,&n);
        err = bytes ? 0 : EINVAL;
    } else {
        err = choice.kind == SKYRIM_ECE_IMPORTED
            ? skyrim_mod_read_ece_slot(launch.profile_fd, choice.index, &bytes, &n)
            : skyrim_mod_read_ece_bundled(launch.data_fd, choice.index, &bytes, &n);
    }
    bool ready = !err && choice.preview_vertices && op->apply && verify_choice(bytes,n,&choice) &&
        ece_slot_vertices((const char *)bytes,n,&vertices) == ECE_VERTEX_OK &&
        ece_vertex_record_encode(&vertices,live.claimed.player_female ? ECE_VERTEX_MODEL_FEMALE : ECE_VERTEX_MODEL_MALE,&record) == ECE_VERTEX_OK;
    free(bytes);
    if (!ready || !identify(c)) return report(SKYRIM_ECE_REPORT_REFUSED);
    if (!skyrim_ece_request_dispatch(&live.owner,live.op.ticket,&choice)) return false;
    MenuVertex call={.op=*op};
    const SkyrimEceVertexLifetime owner={live.owner.actor,live.owner.base,live.target.face,&call,confirmed_vertex,op->apply,claim_menu_fod};
    SkyrimEceVertexResult result=skyrim_ece_live_apply_fresh_vertices(c,&owner,&record);
    if (result==SKYRIM_ECE_VERTEX_REJECTED) release_unused_fod(call.reserved);
    switch (result) {
        case SKYRIM_ECE_VERTEX_VERIFIED:
            if (!report(SKYRIM_ECE_REPORT_VERTEX)) return false;
            if (choice.save_vertices && !queue_vertex_save(&vertices))
                (void)skyrim_ece_request_vertex_readback(&live.owner.scope,live.op.ticket,false);
            return true;
        case SKYRIM_ECE_VERTEX_UNCERTAIN: return report(SKYRIM_ECE_REPORT_UNCONFIRMED);
        case SKYRIM_ECE_VERTEX_CLEANUP_ERROR: return report(SKYRIM_ECE_REPORT_CLEANUP_FAILED);
        default: return report(SKYRIM_ECE_REPORT_REFUSED);
    }
}
