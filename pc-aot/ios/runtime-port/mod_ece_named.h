/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "mod_ece_request.h"
#include "ece_quest_face.h"

typedef struct {
    unsigned id;
    char label[64]; /* Original scaleform translation key from signed INI. */
    int hundredths;
    unsigned sides; /* A signed setting may affect only one direction. */
    bool editable, recorded;
} SkyrimEceNamedControl;
typedef struct { SkyrimEceNamedControl rows[ECE_NAMED_COUNT]; int limit,step; } SkyrimEceNamedControls;
typedef enum { SKYRIM_ECE_NAMED_IDLE, SKYRIM_ECE_NAMED_QUEUED, SKYRIM_ECE_NAMED_SAVED,
               SKYRIM_ECE_NAMED_APPLIED, SKYRIM_ECE_NAMED_REFUSED } SkyrimEceNamedStatus;
bool skyrim_ece_named_list(uint32_t race,unsigned sex,SkyrimEceNamedControls *);
bool skyrim_ece_named_request(const SkyrimEceView *seen,unsigned id,int hundredths);
SkyrimEceNamedStatus skyrim_ece_named_status(void);
