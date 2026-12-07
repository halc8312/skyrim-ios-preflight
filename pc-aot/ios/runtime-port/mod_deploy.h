/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Where a MOD archive keeps its game data. Scores every directory prefix (up
 * to four levels) by entries that look like Skyrim Data content (textures/,
 * meshes/, scripts/, *.esp, *.bsa, ...) case-insensitively. Returns the best
 * score, shortest on ties. Marked Data takes precedence over a sibling src
 * directory or a wrapper that only contains tool-related markers.
 * Returns 1 and the prefix ("" or "Folder/Data/") on success, 0 when no
 * game data was found. *installer is set when fomod/ModuleConfig.xml exists. */
int skyrim_mod_data_root(const char *const *paths, size_t count,
                         char *prefix, size_t capacity, int *installer);

/* Build the launch view: a copy-on-write clone of the original game folder
 * with enabled MOD packages laid over its Data folder, later packages winning.
 * On Apple platforms files are cloned (clonefile), so the view costs almost
 * no space and writes to it never reach the original. Elsewhere independent
 * byte copies are used (tests only).
 *
 * Built in view_dir + ".building" and swapped in by rename; the original game
 * folder and packages are only read. Original *.esm / *.bsa / executable
 * files are never replaced. The view and conflict report carry the same key
 * so a complete generation can be reused. After the report header, each
 * replacement is "relative-path<TAB>losing-owner<TAB>winning-owner\n"
 * (owner -1 = original game, otherwise the package index).
 * Returns 0 or an errno-style code; err receives a short description. */
int skyrim_deploy_build(const char *game_dir, const char *const *package_roots, size_t count,
                        const char *view_dir, const char *conflicts_path, const char *key,
                        char *err, size_t err_capacity);
/* 1 when the view and optional report have the same build key. A NULL key
 * accepts any coherent generation, for recovery of an interrupted swap. */
int skyrim_deploy_matches(const char *view_dir, const char *conflicts_path, const char *key);
/* Stable 64-bit signature of a folder tree (names, sizes, mtimes), for the key. */
int skyrim_tree_signature(const char *dir, uint64_t *signature);
/* Recursive delete that never follows symlinks. 0 on success or absent. */
int skyrim_remove_tree(const char *path);
/* Copy-on-write clone where available, else an independent byte copy. */
int skyrim_clone_file(const char *source, const char *destination);
/* Copy a selected .jslot into the CharGen preset directory of a fresh staged
 * package Data folder, leaving both source and existing files intact. */
int skyrim_mod_stage_racemenu_preset(const char *source, const char *name, const char *data_dir);
/* Lookups under SKSE/Plugins/CharGen/Presets. Returned fd belongs to the caller. */
typedef void (*SkyrimModPresetVisitor)(const char *relative, void *context);
int skyrim_mod_list_racemenu_presets(int data, SkyrimModPresetVisitor visit, void *context);
int skyrim_mod_open_racemenu_preset(int data, const char *relative);
/* Publish an app-owned Inbox snapshot of an ECE 1–40 .slot to an open profile
 * root on the same volume. No overwrite. The caller removes its Inbox snapshot
 * after the attempt. The original file chosen by the user is never linked.
 * slot receives the valid filename's number, or 0 for an unrecognized name. */
int skyrim_mod_publish_ece_slot(int profile, const char *staged, const char *name, unsigned *slot);
/* Save a finished app-owned copy in the first free numbered slot. Existing
 * slots always win, including concurrent publications. ENOSPC if full.
 * slot receives the published number on success or zero on failure. */
int skyrim_mod_publish_ece_copy(int profile, const char *staged, unsigned *slot);
/* Read-only lookups relative to an open profile directory. Return 0 or an
 * errno code, including ENOENT for missing folders, EOVERFLOW for too many
 * entries. Listing reports names only (slot 1 is bit 0), not their safety. */
int skyrim_mod_list_ece_slots(int profile, uint64_t *slots);
/* Read the unique regular file for slot 1..40, up to SKYRIM_ECE_SLOT_LIMIT.
 * Caller frees the raw bytes. On failure, outputs are NULL and zero. */
int skyrim_mod_read_ece_slot(int profile, unsigned slot, uint8_t **bytes, size_t *size);
/* ECE 1.59 named presets under meshes/CharacterMakingExtender/Presets in
 * the open deployed Data directory. Zero-based indices also identify bits
 * in the name inventory. The read and error contracts match profile slots.
 * Names identify candidates only. The winning bytes may have been replaced
 * by another mod. The name is static, or NULL for an invalid index. */
#define SKYRIM_ECE_BUNDLED_COUNT 10
const char *skyrim_mod_ece_bundled_name(unsigned index);
int skyrim_mod_list_ece_bundled(int data, uint64_t *mask);
int skyrim_mod_read_ece_bundled(int data, unsigned index, uint8_t **bytes, size_t *size);
#ifdef __cplusplus
}
#endif
