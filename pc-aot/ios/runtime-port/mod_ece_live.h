/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "PcGuestEceEdit.h"
#include "mod_ece_request.h"
#include <stddef.h>
typedef bool (*SkyrimEceHashBytes)(const void *, size_t, uint8_t [32]);
/* Before starting a guest. Directories are borrowed, then duplicated.
 * No profile is bound before the MOD hook selection succeeds. */
bool skyrim_ece_live_configure(const uint8_t profile[16], int profile_fd, int data_fd, SkyrimEceHashBytes);
bool skyrim_ece_live_enable(void);
void skyrim_ece_live_retire(void *unused, uint64_t previous);
bool skyrim_ece_live_notify(struct CPU *, enum SkyrimEceCommitEvent, uint32_t menu, SkyrimEceCommit *);
