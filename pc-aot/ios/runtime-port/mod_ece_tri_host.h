/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "mod_ece_profile.h"
#include "PcGuestModHooksABI.h"
#include <sys/types.h>

struct CPU;

void skyrim_ece_tri_enable_verified_trial(void);
void skyrim_ece_tri_allow_input(const char *sha256, bool detailed);
bool skyrim_ece_tri_configure(int data, SkyrimEceProfileDigest digest);
void skyrim_ece_tri_retire(void);

/* Historical for this configured launch only. One stock female Nord nose
 * event matched the default ECE head. It says nothing about any slot or
 * other head part and must never authorize a change to the character. */
bool skyrim_ece_nose_app_observed(void);

/* Synchronous only. The caller already holds the engine's live reference
 * to this entry and the corresponding part. A nonzero serial identifies
 * one construction from a verified loose file, never permission to edit. */
uint64_t skyrim_ece_tri_part_source(const struct CPU *cpu, uint32_t path, uint32_t entry,
                                    uint32_t tri, SkyrimEcePartInfo *info);

uint64_t skyrim_ece_tri_app_begin(const struct CPU *cpu, uint32_t path, uint32_t stream);
void skyrim_ece_tri_app_finish(const struct CPU *cpu, uint64_t ticket, uint8_t parsed);
uint64_t skyrim_ece_nose_app_observe(const struct CPU *cpu, enum SkyrimEceNoseNotice site, uint32_t first,
                                    uint32_t second, uint32_t third, uint32_t fourth, uint64_t ticket);

/* Prepared Kernel32 ReadFile, after the original syscall. */
extern _Thread_local bool skyrim_ece_tri_read_pending;
void skyrim_ece_tri_app_read(const struct CPU *cpu, uint32_t caller, uint32_t handle, int fd, ssize_t bytes);
