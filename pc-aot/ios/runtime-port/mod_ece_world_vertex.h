/* The construction hook runs after the original model unlock. This bounded
 * table contains addresses only and never holds game references. The actual
 * player callback must acquire and authenticate matching live objects.
 * Evicting an entry just omits that restore. No lock spans a guest call. */
typedef struct {
    uint64_t serial;
    uint32_t shape, model, extra, positions;
    bool used,named_used,player_owned;
} EceFod;
enum { ECE_FOD_HISTORY = 128 };
static EceFod fod[ECE_FOD_HISTORY];
static pthread_mutex_t fod_lock=PTHREAD_MUTEX_INITIALIZER;
static uint64_t next_fod;
static _Atomic uint64_t fresh_fods, observed_heads;
static atomic_flag world_running=ATOMIC_FLAG_INIT;

/* Only called under fod_lock. Authenticated player instances are kept until
 * stock retires them, including while many other NPCs are being constructed. */
static EceFod *find_fod_serial(uint64_t serial) {
    if (serial) for (unsigned i=0;i<ECE_FOD_HISTORY;++i)
        if (fod[i].serial==serial) return &fod[i];
    return NULL;
}
static void publish_pending_fods(void) {
    uint64_t newest=0;
    for (unsigned i=0;i<ECE_FOD_HISTORY;++i)
        if (!fod[i].used && fod[i].serial>newest) newest=fod[i].serial;
    atomic_store(&fresh_fods,newest);
}

static void clear_world_heads(void) {
    pthread_mutex_lock(&fod_lock);
    memset(fod,0,sizeof fod);
    atomic_store(&fresh_fods,0);
    atomic_store(&observed_heads,0);
    pthread_mutex_unlock(&fod_lock);
}

static void observe_fod(const SkyrimEceFodEvent *e,bool created) {
    if (!e || !e->extra) return;
    pthread_mutex_lock(&fod_lock);
    for (unsigned i=0;i<ECE_FOD_HISTORY;++i)
        if (fod[i].extra==e->extra) fod[i]=(EceFod){0};
    if (created && next_fod!=UINT64_MAX && e->shape && e->model && e->positions) {
        EceFod *oldest=NULL;
        for (unsigned i=0;i<ECE_FOD_HISTORY;++i) {
            if (fod[i].player_owned) continue;
            if (!oldest || fod[i].serial<oldest->serial) oldest=&fod[i];
            if (!fod[i].serial) break;
        }
        if (oldest) {
            uint64_t n=++next_fod;
            *oldest=(EceFod){.serial=n,.shape=e->shape,.model=e->model,.extra=e->extra,.positions=e->positions};
            atomic_store(&observed_heads,n);
        }
    }
    publish_pending_fods();
    pthread_mutex_unlock(&fod_lock);
}

static bool match_fod(EceFod f,uint32_t shape,uint32_t model,uint32_t extra,uint32_t pos) {
    return f.serial && f.shape==shape && f.model==model && f.extra==extra && f.positions==pos;
}

static bool claim_menu_fod(void *ctx,uint32_t shape,uint32_t model,uint32_t extra,uint32_t pos) {
    MenuVertex *request=ctx;
    /* A loaded save can already have contributed its sculpt to this head.
     * Never add a second absolute preset on top of it. Reserve an observed
     * fresh instance before either world or menu performs the update. */
    bool allowed=!skyrim_ece_quest_revision_hint();
    pthread_mutex_lock(&fod_lock);
    for (unsigned i=0;i<ECE_FOD_HISTORY;++i) if (match_fod(fod[i],shape,model,extra,pos)) {
        fod[i].player_owned=true;
        allowed=!fod[i].used;
        if (allowed) {
            fod[i].used=true;
            request->reserved=fod[i].serial;
            publish_pending_fods();
        }
        break;
    }
    pthread_mutex_unlock(&fod_lock);
    return allowed;
}

static void release_unused_fod(uint64_t reserved) {
    if (!reserved) return;
    pthread_mutex_lock(&fod_lock);
    EceFod *f=find_fod_serial(reserved);
    if (f) { f->used=false; publish_pending_fods(); }
    pthread_mutex_unlock(&fod_lock);
}

/* A temporary menu edit also makes the original geometry ineligible for
 * full replay. A new FOD at the same address must have a new serial. */
static void edited_fod(uint32_t shape,uint32_t model,uint32_t extra,uint32_t pos) {
    pthread_mutex_lock(&fod_lock);
    for (unsigned i=0;i<ECE_FOD_HISTORY;++i)
        if (match_fod(fod[i],shape,model,extra,pos)) fod[i].used=true;
    publish_pending_fods();
    pthread_mutex_unlock(&fod_lock);
}

typedef struct {
    uint32_t actor, base, root, face;
    VertexIdentity id;
    uint64_t revision, reserved;
} WorldFace;
static bool cached_world_face(uint32_t actor,uint32_t root,uint32_t *face) {
    uint32_t loaded,scene,process,middle;
    /* The non-TLS third person path 4D52C0 uses LoadedState+20. The
     * first branch of 731590 reads the already-published face through
     * 71FCE0. Never enter the slow lookup or schedule a head rebuild. */
    return w32(actor,0x44,&loaded) && w32(loaded,0x20,&scene) && scene==root &&
           w32(actor,0x88,&process) && w32(process,4,&middle) && w32(middle,0xe0,face) && *face;
}
static bool world_current(CPU *c,const void *ctx) {
    const WorldFace *w=ctx;
    uint32_t player,base,face;
    VertexIdentity id;
    if (rt_current_cpu()!=c || !w32(0x1B2E8E4,0,&player) || player!=w->actor ||
        !w32(player,0x24,&base) || base!=w->base || !vertex_identity(player,base,&id) ||
        id.race!=w->id.race || id.sex!=w->id.sex ||
        !cached_world_face(player,w->root,&face) || face!=w->face ||
        !skyrim_ece_quest_matches(w->revision)) return false;
    if (!w->reserved) return true;
    pthread_mutex_lock(&fod_lock);
    bool current=find_fod_serial(w->reserved)!=NULL;
    pthread_mutex_unlock(&fod_lock);
    return current;
}

static bool claim_world_fod(void *ctx,uint32_t shape,uint32_t model,uint32_t extra,uint32_t pos) {
    WorldFace *w=ctx;
    if (w->reserved) return false;
    pthread_mutex_lock(&fod_lock);
    for (unsigned i=0;i<ECE_FOD_HISTORY;++i) {
        if (fod[i].used || !match_fod(fod[i],shape,model,extra,pos)) continue;
        fod[i].used=true;
        fod[i].player_owned=true;
        w->reserved=fod[i].serial;
        break;
    }
    if (w->reserved) publish_pending_fods();
    pthread_mutex_unlock(&fod_lock);
    return w->reserved!=0;
}

static bool world_vertices(CPU *c,uint32_t root,const SkyrimEceVertexCommit *e) {
    static _Thread_local struct {uint64_t last, revision; uint32_t root; unsigned skip;} pacing;
    uint64_t latest=atomic_load(&fresh_fods);
    if (!latest || !e || !e->apply || live.busy) return false;
    uint64_t hint=skyrim_ece_quest_revision_hint();
    if (!hint || ece_nose_edit_must_discard()) return false;
    uint32_t player,loaded,published,face;
    if (!w32(0x1B2E8E4,0,&player) || player!=e->anchor.actor ||
        !w32(player,0x44,&loaded) || !w32(loaded,0x20,&published) || !published ||
        (root && root!=published) || !cached_world_face(player,published,&face)) return false;
    root=published;
    /* A different head, scene root or newly delivered quest payload should
     * qualify on the very next update. Throttle only repeated attempts for
     * the same authenticated payload and already-observed resources. */
    if (pacing.last==latest && pacing.root==root && pacing.revision==hint && pacing.skip) {
        --pacing.skip;
        return false;
    }
    if (atomic_flag_test_and_set(&world_running)) return false;
    pacing.last=latest; pacing.root=root; pacing.revision=hint; pacing.skip=29;
    WorldFace w={.actor=player,.root=root,.face=face};
    EceVertexRecord record;
    SkyrimEceVertexResult result=SKYRIM_ECE_VERTEX_REJECTED;
    if (w32(w.actor,0x24,&w.base) && vertex_identity(w.actor,w.base,&w.id) &&
        skyrim_ece_quest_current(w.id.race,w.id.sex,&w.revision,&record) && world_current(c,&w)) {
        SkyrimEceVertexLifetime owner={w.actor,w.base,w.face,&w,world_current,e->apply,claim_world_fod};
        result=skyrim_ece_live_apply_fresh_vertices(c,&owner,&record);
        if (result==SKYRIM_ECE_VERTEX_REJECTED) release_unused_fod(w.reserved);
        if (w.reserved && result!=SKYRIM_ECE_VERTEX_REJECTED)
            fprintf(stderr,"IOS_ECE_WORLD_VERTICES schema=1 result=%u\n",(unsigned)result);
        if (result==SKYRIM_ECE_VERTEX_UNCERTAIN) (void)ece_nose_edit_discard();
    }
    atomic_flag_clear(&world_running);
    return result==SKYRIM_ECE_VERTEX_VERIFIED;
}
