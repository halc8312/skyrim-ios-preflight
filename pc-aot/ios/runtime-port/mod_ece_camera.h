/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "mod_ece_request.h"

typedef enum {
    SKYRIM_ECE_LIGHT, SKYRIM_ECE_ZOOM, SKYRIM_ECE_FOV, SKYRIM_ECE_PAN_X,
    SKYRIM_ECE_PAN_Y, SKYRIM_ECE_CENTER
} SkyrimEceCameraControl;

bool skyrim_ece_camera_request(SkyrimEceView shown, SkyrimEceCameraControl kind, int value);
int skyrim_ece_camera_result(void);
