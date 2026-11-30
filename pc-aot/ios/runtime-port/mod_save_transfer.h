/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

/* Read one explicitly selected regular .ess or .skse into an existing
 * private workspace. The caller removes a workspace on cancellation. */
int skyrim_save_transfer_stage(const char *directory, const char *source, const char *leaf);

/* A private workspace with one named LE .ess and an optional validated SKSE
 * Classic container. This checks the ESS header and plugin list, not gameplay
 * semantics or an opaque companion's relationship to the saved game. */
int skyrim_save_transfer_check(const char *directory, const char *ess, int *has_companion);
