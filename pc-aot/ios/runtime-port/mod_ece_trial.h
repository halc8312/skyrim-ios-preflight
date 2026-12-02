/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>
/* Private UUID-profile directory only. Zero means proven clear. A lookup
 * error, symlink, or existing marker always makes the trial unavailable. */
bool skyrim_ece_trial_clear(int directory);
int skyrim_ece_trial_begin(int directory);
bool skyrim_ece_trial_finish(int directory, int marker);
