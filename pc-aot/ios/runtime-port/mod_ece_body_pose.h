/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "ece_quest_face.h"
#include <math.h>
#include <string.h>

/* Names and expressions shared by the three pinned ECE 1.59 standard
 * Human/Elf/Orc slider INIs. Calculate once per player pose. */
enum EceJoint { Head, HeadPos, Neck, Spine2, HandL, HandR, ThighL, ThighR, CalfL, CalfR, Pelvis,
    Dagger, Axe, Sword, Mace, Com, Root, Back, Bow, Quiver, Shield, Weapon, BreastL, BreastR,
    ButtL, ButtR, Waist1, Waist2, JointCount };
static const char *const ece_joint_names[JointCount] = {
    "NPC Head [Head]","CME HeadPos","CME Neck [Neck]","NPC Spine2 [Spn2]",
    "NPC L Hand [LHnd]","NPC R Hand [RHnd]","NPC L Thigh [LThg]","NPC R Thigh [RThg]",
    "NPC L Calf [LClf]","NPC R Calf [RClf]","NPC Pelvis [Pelv]","WeaponDagger","WeaponAxe","WeaponSword",
    "WeaponMace","NPC COM [COM ]","NPC Root [Root]","WeaponBack","WeaponBow","QUIVER","SHIELD","WEAPON",
    "NPC L Breast","NPC R Breast","NPC L Butt","NPC R Butt","CME Spine1","CME Spine2"
};
typedef struct { float scale, y, z; bool set_scale, set_position; } EceJointAdjustment;
static void compose_scale(EceJointAdjustment *joint,float factor) {
    joint->scale *= factor;
    joint->set_scale=true;
}
typedef struct { EceJointAdjustment joint[JointCount]; } EceBodyPose;

static uint16_t ece_body_supported(uint32_t seen, bool female) {
    const uint32_t lower = (1u<<ThighL)|(1u<<ThighR)|(1u<<CalfL)|(1u<<CalfR)|(1u<<Pelvis)|(1u<<Com)|(1u<<Root);
    const uint32_t upper = (1u<<Spine2)|(1u<<Head)|(1u<<Root);
    const uint32_t hands = (1u<<HandL)|(1u<<HandR);
    const uint32_t breasts = (1u<<BreastL)|(1u<<BreastR), butt = (1u<<ButtL)|(1u<<ButtR);
    const uint32_t quiver = (1u<<Bow)|(1u<<Quiver), waist=(1u<<Waist1)|(1u<<Waist2);
    uint16_t mask=0;
    if (seen & (1u<<Head)) mask |= 1u<<(902-ECE_BODY_FIRST_ID);
    if (seen & ((1u<<HeadPos)|(1u<<Neck))) mask |= 1u<<(903-ECE_BODY_FIRST_ID);
    if ((seen & lower)==lower) mask |= 1u<<(904-ECE_BODY_FIRST_ID);
    if ((seen & hands)==hands) mask |= 1u<<(905-ECE_BODY_FIRST_ID);
    if ((seen & upper)==upper) mask |= 1u<<(908-ECE_BODY_FIRST_ID);
    if ((seen & quiver)==quiver) mask |= 1u<<(909-ECE_BODY_FIRST_ID);
    if (female && (seen & breasts)==breasts) mask |= 1u<<(911-ECE_BODY_FIRST_ID);
    if (female && (seen & butt)==butt) mask |= 1u<<(912-ECE_BODY_FIRST_ID);
    if ((seen & waist)==waist) mask |= 1u<<(914-ECE_BODY_FIRST_ID);
    if (seen & ((1u<<Dagger)|(1u<<Axe)|(1u<<Sword)|(1u<<Mace)|(1u<<Back)|(1u<<Weapon)))
        mask |= 1u<<(915-ECE_BODY_FIRST_ID);
    return mask;
}

static inline void ece_body_pose_scaled(EceBodyPose *out, const EceBodySliders *state, uint32_t seen, bool female,unsigned factor) {
    for (unsigned j=0; j<JointCount; ++j) out->joint[j]=(EceJointAdjustment){.scale=1};
    uint16_t present=state->present & ~state->unsupported & ece_body_supported(seen,female);
    for (unsigned id=ECE_BODY_FIRST_ID; id<=ECE_BODY_LAST_ID; ++id) {
        unsigned i=id-ECE_BODY_FIRST_ID;
        if (!(present & (1u<<i))) continue;
        float d=state->delta[i], x=1.f+d;
        if (!isfinite(d) || fabsf(d)>factor*ece_body_limit(id)/100.f || (id!=903 && x<=0)) continue;
        EceJointAdjustment *a=out->joint;
        switch (id) {
        case 902: compose_scale(&a[Head],x); break;
        case 903: {
            EceJointAdjustment *head=&a[(seen & (1u<<HeadPos)) ? HeadPos : Neck];
            head->set_position=true; head->z += 2*d;
            break;
        }
        case 904: {
            compose_scale(&a[ThighL],x); compose_scale(&a[ThighR],x);
            compose_scale(&a[CalfL],1+.2f*d); compose_scale(&a[CalfR],1+.2f*d);
            float denominator = x*x*9.7f + x*59.2113f;
            if (x<1) {
                compose_scale(&a[Pelvis],x);
                for (unsigned j=Dagger; j<=Mace; ++j) compose_scale(&a[j],x);
                denominator *= x;
            }
            compose_scale(&a[Com],68.9113f/denominator);
            compose_scale(&a[Root],125.f*(x<1 ? x*x : x)/(denominator+56.0887f));
            break;
        }
        case 905:
            compose_scale(&a[HandL],female ? x*.8517f : x);
            compose_scale(&a[HandR],female ? x*.8517f : x);
            compose_scale(&a[Shield],1.f/(x)); compose_scale(&a[Weapon],1.f/(x));
            break;
        case 908:
            compose_scale(&a[Spine2],x); compose_scale(&a[Head],1.f/x);
            compose_scale(&a[Back],1.f/(x)); compose_scale(&a[Bow],1.f/(x)); compose_scale(&a[Quiver],1.f/(x));
            compose_scale(&a[Root],120.5f/(29.1f*x+91.4f));
            break;
        case 909: compose_scale(&a[Bow],x); compose_scale(&a[Quiver],x); break;
        case 911: compose_scale(&a[BreastL],x); compose_scale(&a[BreastR],x); break;
        case 912: compose_scale(&a[ButtL],x); compose_scale(&a[ButtR],x); break;
        case 914:
            compose_scale(&a[Waist1],x); compose_scale(&a[Waist2],1.f/x);
            /* Position expressions are in slider displacement units. */
            a[Waist1].set_position=a[Waist2].set_position=true;
            a[Waist1].y -= d*15; a[Waist1].z -= d*8.7487f;
            a[Waist2].y += d/x*15; a[Waist2].z -= d/x*2;
            break;
        case 915:
            for (unsigned j=Dagger; j<=Mace; ++j) compose_scale(&a[j],x);
            for (unsigned j=Back; j<=Weapon; ++j) compose_scale(&a[j],x);
            break;
        }
    }
}
static inline void ece_body_pose(EceBodyPose *out,const EceBodySliders *state,uint32_t seen,bool female) {
    ece_body_pose_scaled(out,state,seen,female,1);
}
