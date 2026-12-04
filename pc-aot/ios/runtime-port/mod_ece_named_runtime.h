/* Immutable source bank; first used only by the opt-in editor or a saved
 * ECE quest containing a named morph. Retain just the two original dense
 * records for each verified pair, not seven complete TRI/INI files. */
static pthread_mutex_t bank_lock=PTHREAD_MUTEX_INITIALIZER;
typedef struct { bool checked,ready; EceNamedPair pairs[ECE_NAMED_COUNT]; } NamedBank;
static NamedBank banks[3][2];
static NamedBank *named_bank(uint32_t race,unsigned sex) {
    if (sex>1 || !skyrim_ece_race_head(race,sex!=0)) return NULL;
    SkyrimEceReferenceGroup group;
    switch (race) {
    case 0x13742: case 0x8883d: case 0x13743: case 0x88840: case 0x13749: case 0x88884:
        group=SKYRIM_ECE_REFERENCE_ELF; break;
    case 0x13747: case 0xa82b9: group=SKYRIM_ECE_REFERENCE_ORC; break;
    default: group=SKYRIM_ECE_REFERENCE_HUMAN; break;
    }
    NamedBank *bank=&banks[group-SKYRIM_ECE_REFERENCE_HUMAN][sex];
    pthread_mutex_lock(&bank_lock);
    if (!bank->checked && launch.enabled) {
        bank->checked=true;
        SkyrimEceNamedAssets files={0};
        if (skyrim_ece_profile_named_assets(launch.data_fd,group,sex!=0,launch.hash,&files)==SKYRIM_ECE_PROFILE_MATCH) {
            EceExtraInput input={.ini={files.data[0],files.size[0]}};
            for (unsigned i=0;i<ECE_EXTRA_SOURCES;++i)
                input.head[i]=(EceExtraBytes){files.data[i+1],files.size[i+1]};
            const unsigned vertices=sex?996:898;
            if (ece_extra_named_bank(&input,vertices,bank->pairs)==ECE_EXTRA_OK) {
                unsigned usable=0;
                bool ordered=true;
                for (unsigned i=0;i<ECE_NAMED_COUNT;++i) {
                    if (bank->pairs[i].id!=ece_named_id(i)) ordered=false;
                    usable+=bank->pairs[i].triples[0]!=NULL;
                }
                size_t stride=vertices*6;
                uint8_t *dst=ordered && usable ? malloc(usable*2*stride) : NULL;
                if (dst) {
                    for (unsigned i=0;i<ECE_NAMED_COUNT;++i) if (bank->pairs[i].triples[0]) {
                        for (unsigned j=0;j<2;++j) {
                            memcpy(dst,bank->pairs[i].triples[j],stride);
                            bank->pairs[i].triples[j]=dst;
                            dst+=stride;
                        }
                    }
                    bank->ready=true;
                }
            }
            for (unsigned i=0;i<SKYRIM_ECE_NAMED_ASSETS;++i) free(files.data[i]);
        }
    }
    bool ready=bank->ready;
    pthread_mutex_unlock(&bank_lock);
    return ready?bank:NULL;
}

static bool named_menu(SkyrimEceView v) {
    return v.enabled && v.menu_open && !v.quarantined && skyrim_ece_race_head(v.player_race,v.player_female);
}
bool skyrim_ece_named_list(uint32_t race,unsigned sex,SkyrimEceNamedControls *out) {
    SkyrimEceView v=skyrim_ece_request_snapshot();
    SkyrimVmScope vm;
    if (!out || race!=v.player_race || sex!=v.player_female || !named_menu(v) || !skyrim_vm_scope_current(&vm))
        return false;
    NamedBank *bank=named_bank(race,sex);
    if (!bank) return false;
    EceNamedSliders values={0};
    uint64_t revision;
    (void)skyrim_ece_quest_named_current(race,sex,&revision,&values);
    for (unsigned i=0;i<ECE_NAMED_COUNT;++i) {
        out->rows[i]=(SkyrimEceNamedControl){.id=bank->pairs[i].id,
            .hundredths=(int)lroundf(100.f*values.value[i]),.editable=values.state[i]!=2 && bank->pairs[i].triples[0]};
        memcpy(out->rows[i].label,bank->pairs[i].label,sizeof out->rows[i].label);
    }
    return true;
}
typedef struct {
    SkyrimVmScope vm;
    SkyrimEceScope scope;
    uint64_t ticket,deadline;
    unsigned id,attempts;
    uint32_t race;
    bool female;
    int value;
} NamedSave;
static pthread_mutex_t named_lock=PTHREAD_MUTEX_INITIALIZER;
static _Atomic SkyrimEceNamedStatus named_status;
static NamedSave named_save;
static uint64_t next_named;
SkyrimEceNamedStatus skyrim_ece_named_status(void) {return atomic_load(&named_status);}

bool skyrim_ece_named_request(const SkyrimEceView *seen,unsigned id,int hundredths) {
    int i=ece_named_index(id);
    SkyrimEceView v=skyrim_ece_request_snapshot();
    SkyrimVmScope vm;
    uint64_t now=vertex_clock();
    if (!seen || i<0 || hundredths>100 || hundredths< -100 || !named_menu(v) ||
        !named_menu(*seen) || !now || seen->scope.profile_generation!=v.scope.profile_generation ||
        seen->scope.menu_generation!=v.scope.menu_generation || seen->player_race!=v.player_race || seen->player_female!=v.player_female || !skyrim_vm_scope_current(&vm))
        return false;
    NamedBank *bank=named_bank(v.player_race,v.player_female);
    if (!bank || !bank->pairs[i].triples[0]) return false;
    EceNamedSliders current={0};
    uint64_t revision;
    if (skyrim_ece_quest_named_current(v.player_race,v.player_female,&revision,&current) && current.state[i]==2) return false;
    pthread_mutex_lock(&named_lock);
    bool available=next_named<UINT64_MAX && atomic_load(&named_status)!=SKYRIM_ECE_NAMED_QUEUED;
    if (available) {
        named_save=(NamedSave){vm,v.scope,++next_named,now+UINT64_C(25000000000),id,0,v.player_race,v.player_female,hundredths};
        atomic_store(&named_status,SKYRIM_ECE_NAMED_QUEUED);
    }
    pthread_mutex_unlock(&named_lock);
    return available;
}
static void cancel_named_save(bool retire) {
    pthread_mutex_lock(&named_lock);
    bool queued=atomic_load(&named_status)==SKYRIM_ECE_NAMED_QUEUED;
    bool attempted=queued && named_save.attempts;
    if (queued || retire) {
        named_save.ticket=0;
        atomic_store(&named_status,queued ? SKYRIM_ECE_NAMED_REFUSED : SKYRIM_ECE_NAMED_IDLE);
    }
    pthread_mutex_unlock(&named_lock);
    if (attempted) skyrim_ece_quest_cancel_edit();
}
extern bool skyrim_ece_quest_edit_named(CPU *,unsigned,int);
static bool poll_named_save(CPU *cpu) {
    if (atomic_load(&named_status)!=SKYRIM_ECE_NAMED_QUEUED) return false;
    pthread_mutex_lock(&named_lock);
    NamedSave request=named_save;
    if (request.ticket) ++named_save.attempts;
    pthread_mutex_unlock(&named_lock);
    if (!request.ticket) return false;
    SkyrimEceView v=skyrim_ece_request_snapshot();
    SkyrimVmScope vm;
    uint32_t p,b;
    uint64_t now=vertex_clock();
    VertexIdentity identity;
    bool valid=named_menu(v) && now && now<request.deadline && request.attempts<1800 &&
        v.scope.profile_generation==request.scope.profile_generation && v.scope.menu_generation==request.scope.menu_generation &&
        skyrim_vm_scope_current(&vm) && vm.epoch==request.vm.epoch && vm.registry==request.vm.registry &&
        w32(0x1B2E8E4,0,&p) && w32(p,0x24,&b) && vertex_identity(p,b,&identity) &&
        identity.race==request.race && identity.sex==request.female && v.player_race==request.race && v.player_female==request.female;
    bool saved=valid && skyrim_ece_quest_edit_named(cpu,request.id,request.value);
    if (!valid || saved) {
        pthread_mutex_lock(&named_lock);
        bool same=named_save.ticket==request.ticket && atomic_load(&named_status)==SKYRIM_ECE_NAMED_QUEUED;
        if (same) atomic_store(&named_status,saved?SKYRIM_ECE_NAMED_SAVED:SKYRIM_ECE_NAMED_REFUSED);
        pthread_mutex_unlock(&named_lock);
        if (same && !valid && request.attempts) skyrim_ece_quest_cancel_edit();
    }
    return true;
}

/* At most one source record is submitted per stock player-scene update.
 * The coordinates from a previous confirmed update allow subtraction only
 * while exactly that result is still present in the same FOD. */
static atomic_flag named_rendering=ATOMIC_FLAG_INIT;
static struct {
    uint64_t serial,last_head,last_revision;
    uint32_t last_root,last_face;
    unsigned skip;
    float applied[ECE_NAMED_COUNT],after[3*996];
    bool has_result;
} named_shape;
typedef struct {
    uint32_t actor,base,root,face;
    uint64_t revision,receipt;
    VertexIdentity identity;
    NamedBank *bank;
    EceNamedSliders wanted;
    unsigned step;
    float next;
    bool done;
} NamedWorld;

static bool named_current(CPU *cpu,const void *context) {
    const NamedWorld *w=context;
    uint32_t actor,base,face;
    uint64_t revision;
    EceNamedSliders check;
    VertexIdentity identity;
    if (rt_current_cpu()!=cpu || !w32(0x1B2E8E4,0,&actor) || actor!=w->actor || !w32(actor,0x24,&base) ||
        base!=w->base || !vertex_identity(actor,base,&identity) || identity.race!=w->identity.race || identity.sex!=w->identity.sex || !cached_world_face(actor,w->root,&face) || face!=w->face ||
        !skyrim_ece_quest_named_current(identity.race,identity.sex,&revision,&check) || revision!=w->revision) return false;
    if (!w->receipt) return true;
    pthread_mutex_lock(&fod_lock);
    bool current=fod[(w->receipt-1)%ECE_FOD_HISTORY].serial==w->receipt;
    pthread_mutex_unlock(&fod_lock);
    return current;
}
static bool prepare_named(void *ctx,const EceHeadPart *p,const EceGeometryModel *m,const float *actual,
                          EceVertexRecord *out) {
    NamedWorld *w=ctx;
    pthread_mutex_lock(&fod_lock);
    for (unsigned i=0;i<ECE_FOD_HISTORY;++i) if (match_fod(fod[i],p->geometry,p->model_data,m->extra,m->extra_positions)) {
        if (!fod[i].named_used || fod[i].serial==named_shape.serial) w->receipt=fod[i].serial;
        break;
    }
    pthread_mutex_unlock(&fod_lock);
    if (!w->receipt) return false;
    if (w->receipt!=named_shape.serial) {
        named_shape.serial=w->receipt;
        memset(named_shape.applied,0,sizeof named_shape.applied);
        named_shape.has_result=false;
    }
    if (named_shape.has_result && memcmp(actual,named_shape.after,w->identity.n*3*sizeof(float))) return false;
    for (unsigned i=0;i<ECE_NAMED_COUNT;++i) {
        if (w->wanted.state[i]==2 || !w->bank->pairs[i].triples[0]) continue;
        float old=named_shape.applied[i],wanted=w->wanted.value[i];
        if (old==wanted) continue;
        /* Remove the exact previous record first. On the next update add
         * the opposite/new record with its own authored scale. */
        float value=old ? old : wanted;
        unsigned side=value<0 ? 0 : 1;
        const EceNamedPair *pair=&w->bank->pairs[i];
        out->vertices=p->vertices;
        out->scale=pair->scale[side]*fabsf(value);
        if (old) out->scale=-out->scale;
        for (unsigned j=0;j<p->vertices*3;++j)
            out->delta[j]=(int16_t)ece_tri_i16(pair->triples[side]+2*j);
        w->step=i;
        w->next=old ? 0 : wanted;
        return true;
    }
    w->done=true;
    return false;
}
static void verified_named(void *ctx,const float *after) {
    const NamedWorld *w=ctx;
    pthread_mutex_lock(&fod_lock);
    EceFod *f=&fod[(w->receipt-1)%ECE_FOD_HISTORY];
    if (f->serial==w->receipt) {
        f->named_used=true;
        named_shape.applied[w->step]=w->next;
        memcpy(named_shape.after,after,w->identity.n*3*sizeof(float));
        named_shape.has_result=true;
    }
    pthread_mutex_unlock(&fod_lock);
}
static void acknowledge_named(const NamedWorld *w) {
    if (atomic_load(&named_status)!=SKYRIM_ECE_NAMED_SAVED) return;
    SkyrimVmScope vm;
    if (!skyrim_vm_scope_current(&vm)) return;
    pthread_mutex_lock(&named_lock);
    int i=ece_named_index(named_save.id);
    if (atomic_load(&named_status)==SKYRIM_ECE_NAMED_SAVED && i>=0 && vm.epoch==named_save.vm.epoch &&
        vm.registry==named_save.vm.registry && w->identity.race==named_save.race && w->identity.sex==named_save.female && w->wanted.state[i]==1 &&
        fabsf(named_shape.applied[i]-(float)named_save.value/100.f)<0.000001f)
        atomic_store(&named_status,SKYRIM_ECE_NAMED_APPLIED);
    pthread_mutex_unlock(&named_lock);
}
static bool world_named(CPU *cpu,uint32_t root,const SkyrimEceVertexCommit *op) {
    const uint64_t revision=skyrim_ece_quest_named_revision_hint(),newest=atomic_load(&observed_heads);
    if (!revision || !newest || !op || !op->apply || live.busy || ece_nose_edit_must_discard() ||
        atomic_flag_test_and_set(&named_rendering)) return false;
    NamedWorld w={.actor=op->anchor.actor};
    uint32_t actor,loaded;
    bool applied=false;
    if (!w32(0x1B2E8E4,0,&actor) || actor!=w.actor || !w32(actor,0x24,&w.base) || !vertex_identity(actor,w.base,&w.identity) ||
        !w32(actor,0x44,&loaded) || !w32(loaded,0x20,&w.root) || !w.root || (root && root!=w.root) ||
        !cached_world_face(actor,w.root,&w.face)) goto done;
    if (named_shape.last_head==newest && named_shape.last_revision==revision &&
        named_shape.last_root==w.root && named_shape.last_face==w.face && named_shape.skip &&
        !(named_shape.skip==UINT_MAX && atomic_load(&named_status)==SKYRIM_ECE_NAMED_SAVED)) {
        if (named_shape.skip!=UINT_MAX) --named_shape.skip;
        goto done;
    }
    named_shape.last_head=newest; named_shape.last_revision=revision;
    named_shape.last_root=w.root; named_shape.last_face=w.face;
    named_shape.skip=29;
    if (!skyrim_ece_quest_named_current(w.identity.race,w.identity.sex,&w.revision,&w.wanted) ||
        w.revision!=revision || !(w.bank=named_bank(w.identity.race,w.identity.sex))) goto done;
    SkyrimEceVertexLifetime owner={actor,w.base,w.face,&w,named_current,op->apply,NULL};
    VertexProjection projection={.prepare=prepare_named,.verified=verified_named};
    SkyrimEceVertexResult result=apply_face_record(cpu,&owner,NULL,&projection);
    if (result==SKYRIM_ECE_VERTEX_VERIFIED) {
        named_shape.skip=0;
        applied=true;
    } else if (w.done && named_current(cpu,&w)) {
        acknowledge_named(&w);
        named_shape.skip=UINT_MAX;
    } else if (result==SKYRIM_ECE_VERTEX_UNCERTAIN) (void)ece_nose_edit_discard();
done:
    atomic_flag_clear(&named_rendering);
    return applied;
}
