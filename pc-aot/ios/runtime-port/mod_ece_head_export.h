/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "mod_ece_request.h"
#include "mod_ece_head_file.h"
int skyrim_ece_head_export_request(const SkyrimEceView *view);
int skyrim_ece_head_export_result(const SkyrimEceView *view,char leaf[SKYRIM_ECE_HEAD_NAME_CAP]);
