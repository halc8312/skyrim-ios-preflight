/* SPDX-License-Identifier: GPL-3.0-only
 * Included by the normal guest bridge. Only the original task-queue thread
 * owns movie, PlayerCamera and NiCamera pointers. UIKit passes small commands. */
#include "mod_ece_camera.h"
extern uint32_t skse_menu_view(const char *);
extern void skse_gfx_read(CPU *,uint32_t,const char *,uint32_t);
extern void skse_gfx_clean(CPU *,uint32_t);
extern void skse_gfx_number(CPU *,uint32_t,const char *,double);
extern uint32_t skse_member(CPU *,uint32_t,uint32_t,int,const uint32_t *);
extern bool skse_ece_light_registered(CPU *);

#define ECE_PANEL "_root.RaceSexMenuBaseInstance.RaceSexPanelsInstance"
typedef struct { SkyrimEceView owner; SkyrimEceCameraControl kind; int value; } CameraCommand;
static CameraCommand camera_command;
static pthread_mutex_t camera_command_lock=PTHREAD_MUTEX_INITIALIZER;
static atomic_bool camera_waiting;
static atomic_int camera_result;
static struct {
    SkyrimEceView owner;
    SkyrimVmScope vm;
    uint32_t player_camera,node,view;
    float original[12],last[12],original_fov,last_fov;
    int horizontal,vertical;
    bool pose,fov;
} camera_scene;

static bool camera_same(SkyrimEceView a,SkyrimEceView b) {
    return a.enabled && b.enabled && !a.quarantined && !b.quarantined && a.menu_open && b.menu_open &&
        a.scope.profile_generation==b.scope.profile_generation && a.scope.menu_generation==b.scope.menu_generation &&
        !memcmp(a.scope.profile,b.scope.profile,sizeof a.scope.profile) &&
        a.player_race==b.player_race && a.player_female==b.player_female;
}
bool skyrim_ece_camera_request(SkyrimEceView seen,SkyrimEceCameraControl kind,int value) {
    bool valid=false;
    switch(kind) {
        case SKYRIM_ECE_LIGHT:valid=value>=0 && value<=4;break;
        case SKYRIM_ECE_ZOOM:valid=value>=0 && value<=2;break;
        case SKYRIM_ECE_FOV:valid=value>=5 && value<=120;break;
        case SKYRIM_ECE_PAN_X:case SKYRIM_ECE_PAN_Y:valid=value==5 || value==-5;break;
        case SKYRIM_ECE_CENTER:valid=value==0;break;
    }
    if(!valid || !camera_same(seen,skyrim_ece_request_snapshot())) return false;
    pthread_mutex_lock(&camera_command_lock);
    bool free_slot=!atomic_load(&camera_waiting);
    if(free_slot) {
        camera_command=(CameraCommand){seen,kind,value};
        atomic_store(&camera_waiting,true);
    }
    pthread_mutex_unlock(&camera_command_lock);
    return free_slot;
}
int skyrim_ece_camera_result(void) {return atomic_exchange(&camera_result,0);}

static bool camera_number(CPU *cpu,uint32_t view,const char *path,uint32_t temp,double *out) {
    skse_gfx_read(cpu,view,path,temp);
    bool number=(M32(temp+4)&0x8f)==3;
    if(number) memcpy(out,MEM+temp+8,8);
    skse_gfx_clean(cpu,temp);
    return number && isfinite(*out);
}
static bool camera_call(CPU *cpu,uint32_t panel,const char *method,uint32_t argument,unsigned count) {
    uint32_t name=gstrdup(method);
    if(!name) return false;
    uint32_t type=M32(panel+4)&0x8f, args[]={M32(panel+8),0,name,argument,count,type==8};
    bool ran=(uint8_t)skse_member(cpu,0x922ed0,M32(panel),6,args)!=0;
    gfree(name);
    return ran;
}
static bool camera_objects(uint32_t *player,uint32_t *node) {
    uint32_t p,vt;
    if(!w32(0x12e7288,0,&p) || !w32(p,0,&vt) || vt!=0x10e3244 || p>=GUEST_VA_END-0xb4) return false;
    *player=p;
    if(!node) return true;
    uint32_t root,array;uint16_t capacity,used;
    if(!w32(p,0x1c,&root) || !w32(root,0xac,&array) || !field(root,0xb0,&capacity,2) ||
       !field(root,0xb4,&used,2) || !used || used>capacity || capacity>1024) return false;
    uint32_t match=0;
    for(unsigned i=0;i<capacity;++i) {
        uint32_t child,parent,name;char text[sizeof "WorldRoot Camera"];
        if(!w32(array,4*i,&child)) return false;
        if(!child || !w32(child,0,&vt) || vt!=0x1117cfc || !w32(child,8,&name) ||
           !field(name,0,text,sizeof text) || memcmp(text,"WorldRoot Camera",sizeof text)) continue;
        if(match || !w32(child,0x18,&parent) || parent!=root || child>=GUEST_VA_END-0x160) return false;
        match=child;
    }
    if(match) *node=match;
    return match!=0;
}
static void camera_world_update(CPU *cpu,uint32_t node,uint32_t update) {
    memset(MEM+update,0,32);
    skse_member(cpu,0xab8f30,node,1,&update);
}
/* Same Euler convention and 90-degree axes as the LE extension. The
 * final three values are the NiCamera's local translation, all zero for
 * ECE's mouse orbit. Skyrim composes the world and projection matrices. */
static void camera_pose(int horizontal,int vertical,float m[12]) {
    const double radians=3.14159265358979323846/180.;
    float x=(float)(90.*radians), y=(float)(vertical*radians), z=(float)(horizontal*radians+90.*radians);
    float cx=cosf(x),sx=sinf(x),cy=cosf(y),sy=sinf(y),cz=cosf(z),sz=sinf(z);
    m[0]=cz*cy; m[1]=cz*sy*sx-sz*cx; m[2]=cz*sy*cx+sz*sx;
    m[3]=sz*cy; m[4]=sz*sy*sx+cz*cx; m[5]=sz*sy*cx-cz*sx;
    m[6]=-sy; m[7]=cy*sx; m[8]=cy*cx;
    m[9]=m[10]=m[11]=0;
}
static bool camera_orbit(CPU *cpu,const CameraCommand *q,uint32_t player,uint32_t temp) {
    uint32_t p,node;
    if(!camera_objects(&p,&node) || p!=player) return false;
    if(camera_scene.pose && (camera_scene.node!=node || memcmp(MEM+node+0x20,camera_scene.last,sizeof camera_scene.last))) {
        camera_scene.pose=false; camera_scene.horizontal=camera_scene.vertical=0;
        return false;
    }
    if(!camera_scene.pose) {
        if(!field(node,0x20,camera_scene.original,sizeof camera_scene.original)) return false;
        for(unsigned i=0;i<12;++i) if(!isfinite(camera_scene.original[i])) return false;
        camera_scene.node=node;
    }
    int x=camera_scene.horizontal, y=camera_scene.vertical;
    if(q->kind==SKYRIM_ECE_CENTER) x=y=0;
    if(q->kind==SKYRIM_ECE_PAN_X) x+=q->value;
    if(q->kind==SKYRIM_ECE_PAN_Y) y+=q->value;
    x=x>15?15 : x< -15?-15:x; y=y>10?10 : y< -10?-10:y;
    camera_pose(x,y,camera_scene.last);
    memcpy(MEM+node+0x20,camera_scene.last,sizeof camera_scene.last);
    camera_world_update(cpu,node,temp);
    camera_scene.pose=true; camera_scene.horizontal=x; camera_scene.vertical=y;
    return true;
}
static bool camera_zoom(CPU *cpu,const CameraCommand *q,uint32_t view,uint32_t panel,uint32_t temp,uint32_t p) {
    double prior,preference;
    if(!camera_number(cpu,view,ECE_PANEL ".iExCharGenIsZoom",temp,&prior) || prior<0 || prior>2 ||
       !camera_number(cpu,view,ECE_PANEL ".iExCharGenZoomFov",temp,&preference) || preference<5 || preference>120)
        return false;
    float base,old;
    if(!field(p,0xb0,&base,4) || !field(p,0xac,&old,4) || !isfinite(base) || base<=0 || base>=180 ||
       !isfinite(old) || old<=0 || old>=180) return false;
    if(!camera_scene.fov || old!=camera_scene.last_fov) camera_scene.original_fov=old;
    int state=q->kind==SKYRIM_ECE_FOV ? 2:q->value;
    float desired=(float)(q->kind==SKYRIM_ECE_FOV ? q->value : state==2 ? preference : base);
    skse_gfx_number(cpu,panel,"iExCharGenDefaultFov",base);
    /* Commit the preference after the menu accepts the requested position.
     * This also leaves the previous value intact if the movie rejects it. */
    /* Close-up changes FOV without calling ZoomPC itself. First enter
     * the original near position if coming directly from full body. */
    if(state==2 && prior==0) {
        M32(temp+4)=3; double near=1; memcpy(MEM+temp+8,&near,8);
        if(!camera_call(cpu,panel,"ExCharGenChangeZoom",temp,1)) return false;
    }
    M32(temp+4)=3; double target=state;memcpy(MEM+temp+8,&target,8);
    if(!camera_call(cpu,panel,"ExCharGenChangeZoom",temp,1)) return false;
    memset(MEM+temp,0,16);
    double after;
    if(!camera_number(cpu,view,ECE_PANEL ".iExCharGenIsZoom",temp,&after) || after!=state) return false;
    if(q->kind==SKYRIM_ECE_FOV) skse_gfx_number(cpu,panel,"iExCharGenZoomFov",desired);
    memcpy(MEM+p+0xac,&desired,4);
    camera_scene.last_fov=desired;
    camera_scene.fov=true;
    return true;
}
static bool camera_apply(CPU *cpu,const CameraCommand *q,SkyrimVmScope vm,uint32_t view,uint32_t temp) {
    uint32_t panel=temp+32;
    skse_gfx_read(cpu,view,ECE_PANEL,panel);
    uint32_t type=M32(panel+4)&0x8f;
    double mode,naming;
    uint32_t p;
    if((type!=8 && type!=7) || !camera_number(cpu,view,ECE_PANEL ".Mode",temp,&mode) ||
       !camera_number(cpu,view,ECE_PANEL ".NAME_ENTRY",temp,&naming) || mode==naming ||
       !camera_objects(&p,NULL)) return false;
    if((camera_scene.pose || camera_scene.fov) && camera_scene.player_camera!=p) return false;
    camera_scene.owner=q->owner;camera_scene.vm=vm;camera_scene.view=view;camera_scene.player_camera=p;
    if(q->kind==SKYRIM_ECE_LIGHT) {
        double current;
        if(!skse_ece_light_registered(cpu) || !camera_number(cpu,view,ECE_PANEL ".iExCharGenLightState",temp,&current) ||
           current<0 || current>4) return false;
        /* Invoke the original button once. It sends the requested final
         * state to the ECE quest, including when switching 4 -> 0. */
        skse_gfx_number(cpu,panel,"iExCharGenLightState",(q->value+4)%5);
        if(camera_call(cpu,panel,"ExCharGenChangeLight",0,0) &&
           camera_number(cpu,view,ECE_PANEL ".iExCharGenLightState",temp,&mode) && mode==q->value) return true;
        skse_gfx_number(cpu,panel,"iExCharGenLightState",current);return false;
    }
    if(q->kind==SKYRIM_ECE_ZOOM || q->kind==SKYRIM_ECE_FOV) return camera_zoom(cpu,q,view,panel,temp,p);
    return camera_orbit(cpu,q,p,temp);
}
static void camera_restore(CPU *cpu,bool same_vm,uint32_t temp) {
    uint32_t p,node;
    if(same_vm && camera_objects(&p,NULL) && p==camera_scene.player_camera) {
        if(camera_scene.fov && !memcmp(MEM+p+0xac,&camera_scene.last_fov,4))
            memcpy(MEM+p+0xac,&camera_scene.original_fov,4);
        if(camera_scene.pose && camera_objects(&p,&node) && node==camera_scene.node &&
           !memcmp(MEM+node+0x20,camera_scene.last,sizeof camera_scene.last)) {
            memcpy(MEM+node+0x20,camera_scene.original,sizeof camera_scene.original);
            camera_world_update(cpu,node,temp);
        }
    }
    memset(&camera_scene,0,sizeof camera_scene);
}
static void ece_camera_pump(CPU *cpu) {
    if(!atomic_load(&camera_waiting) && !camera_scene.pose && !camera_scene.fov) return;
    SkyrimEceView now=skyrim_ece_request_snapshot();
    SkyrimVmScope vm={0};
    bool vm_ok=skyrim_vm_scope_current(&vm);
    bool retained=camera_scene.pose || camera_scene.fov;
    bool same_vm=vm_ok && camera_scene.vm.epoch==vm.epoch && camera_scene.vm.registry==vm.registry;
    /* A close notification already changes the menu generation. Walk the
     * movie list only when consuming new input, including on a hot frame. */
    bool pending_snapshot=atomic_load(&camera_waiting);
    bool owned=same_vm && camera_same(now,camera_scene.owner);
    if(retained && owned && !pending_snapshot) return;
    uint32_t view=pending_snapshot ? skse_menu_view("RaceSex Menu") : 0;
    bool restore=retained && (!same_vm || !camera_same(now,camera_scene.owner) || !view || view!=camera_scene.view);
    if(!restore && !atomic_load(&camera_waiting)) return;
    uint32_t temp=gmalloc(48);
    if(!temp) return;
    memset(MEM+temp,0,48);
    if(restore) camera_restore(cpu,same_vm,temp);
    CameraCommand request={0};
    pthread_mutex_lock(&camera_command_lock);
    bool pending=atomic_exchange(&camera_waiting,false);
    if(pending) request=camera_command;
    pthread_mutex_unlock(&camera_command_lock);
    if(pending) {
        bool done=vm_ok && view && camera_same(now,request.owner) && camera_apply(cpu,&request,vm,view,temp);
        atomic_store(&camera_result,done?1:-1);
    }
    skse_gfx_clean(cpu,temp+32);
    gfree(temp);
}
#undef ECE_PANEL
