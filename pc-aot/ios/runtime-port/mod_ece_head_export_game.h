/* SPDX-License-Identifier: GPL-3.0-only */
/* Included in the retained game thread's normal MOD host. */
#include "mod_ece_head_export.h"
#include "mod_ece_head_asset.h"
#include "mod_ece_head_mesh.h"
#include <errno.h>

extern int ece_geometry_export_head(CPU *,uint32_t,uint32_t,uint32_t,unsigned,EceNoseRead,void *,EceHeadExportMesh *);
static pthread_mutex_t head_export_lock=PTHREAD_MUTEX_INITIALIZER;
static atomic_bool head_requested;
static _Thread_local uint64_t head_next_attempt;
static struct {
    SkyrimEceScope owner;
    uint64_t serial, deadline;
    int status;
    char leaf[SKYRIM_ECE_HEAD_NAME_CAP];
} head_export;

static bool head_owner(const SkyrimEceScope *owner,const SkyrimEceView *view) {
    return view && view->enabled && !view->quarantined && owner->profile_generation &&
        owner->profile_generation==view->scope.profile_generation &&
        !memcmp(owner->profile,view->scope.profile,sizeof owner->profile);
}
static void retire_head_export(void) {
    pthread_mutex_lock(&head_export_lock);
    atomic_store(&head_requested,false);
    ++head_export.serial;
    head_export.owner=(SkyrimEceScope){0};
    head_export.status=ENOENT;
    pthread_mutex_unlock(&head_export_lock);
}
int skyrim_ece_head_export_request(const SkyrimEceView *view) {
    SkyrimEceView now=skyrim_ece_request_snapshot();
    uint64_t clock=vertex_clock();
    if(!view || !clock || !head_owner(&view->scope,&now))return ESTALE;
    pthread_mutex_lock(&head_export_lock);
    int error=0;
    if(head_owner(&head_export.owner,&now) && head_export.status==EINPROGRESS)error=EINPROGRESS;
    else {
        head_export.owner=now.scope;
        ++head_export.serial;
        head_export.deadline=clock+UINT64_C(120000000000);
        head_export.status=EINPROGRESS;
        head_export.leaf[0]=0;
        atomic_store(&head_requested,true);
    }
    pthread_mutex_unlock(&head_export_lock);
    return error;
}
int skyrim_ece_head_export_result(const SkyrimEceView *view,char leaf[SKYRIM_ECE_HEAD_NAME_CAP]) {
    if(!leaf)return EINVAL;
    leaf[0]=0;
    SkyrimEceView live_view=skyrim_ece_request_snapshot();
    pthread_mutex_lock(&head_export_lock);
    int error=head_owner(&head_export.owner,view) && head_owner(&head_export.owner,&live_view)?head_export.status:ENOENT;
    if(!error)memcpy(leaf,head_export.leaf,sizeof head_export.leaf);
    pthread_mutex_unlock(&head_export_lock);
    return error;
}

static int read_export_model(void *ctx,const char *path,uint8_t **bytes,size_t *length) {
    return skyrim_ece_read_head_asset(ctx,path,ECE_HEAD_EXPORT_LIMIT,bytes,length);
}
static int capture_player_head(CPU *cpu,EceHeadExportMesh *mesh) {
    uint8_t type;
    uint32_t actor,npc,id;
    if(!w32(0x1B2E8E4,0,&actor)||!w32(actor,0x24,&npc)||!w32(npc,0xc,&id)||id!=7||
       !field(npc,0x12,&type,1)||type!=0x2b)return EAGAIN;
    if(!ece_tri_stock_begin(cpu,read_guest,NULL))return EBUSY;
    EceNoseTarget t={.scope={.actor=actor,.base=npc}};
    bool ok=parts(cpu,&t);
    bool released=ece_tri_stock_end(cpu);
    if(!released)return ENOTSUP;
    if(!ok)return EAGAIN;
    int e=ece_geometry_export_head(cpu,t.face,npc,t.list,t.count,read_guest,NULL,mesh);
    if(!e && (!w32(0x1B2E8E4,0,&id)||id!=actor||!w32(actor,0x24,&id)||id!=npc))e=ESTALE;
    return e;
}
static void export_head_tick(CPU *cpu) {
    if(!atomic_load_explicit(&head_requested,memory_order_relaxed))return;
    uint64_t now=vertex_clock();
    if(now<head_next_attempt)return;
    if(!atomic_exchange(&head_requested,false))return;
    head_next_attempt=now+UINT64_C(250000000);
    pthread_mutex_lock(&head_export_lock);
    uint64_t serial=head_export.serial,deadline=head_export.deadline;
    SkyrimEceScope owner=head_export.owner;
    pthread_mutex_unlock(&head_export_lock);
    SkyrimEceView view=skyrim_ece_request_snapshot();
    int e=head_owner(&owner,&view)?0:ESTALE;
    if(!e && vertex_clock()>=deadline)e=ETIMEDOUT;
    EceHeadExportMesh *mesh=e?NULL:calloc(1,sizeof *mesh);
    if(!e)e=mesh?capture_player_head(cpu,mesh):ENOMEM;
    uint8_t *data=NULL;
    size_t length=0;
    /* Capture returns with all scene and extra-data locks released. Only
     * this explicit action performs stock BSIStream lookup/serialization. */
    if(!e)e=skyrim_ece_encode_head_nif(mesh,read_export_model,cpu,&data,&length);
    skyrim_ece_free_head_mesh(mesh);
    view=skyrim_ece_request_snapshot();
    pthread_mutex_lock(&head_export_lock);
    if(head_export.serial==serial) {
        if(!head_owner(&owner,&view))e=ESTALE;
        if((e==EBUSY||e==EAGAIN) && vertex_clock()<deadline)
            atomic_store(&head_requested,true);
        else {
            if(!e)e=skyrim_ece_write_head_nif(launch.profile_fd,data,length,head_export.leaf);
            head_export.status=e;
        }
    }
    pthread_mutex_unlock(&head_export_lock);
    free(data);
}
