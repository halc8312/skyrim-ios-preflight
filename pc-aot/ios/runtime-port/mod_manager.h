/* SPDX-License-Identifier: GPL-3.0-only
 * MOD packages, profiles, launch view, safe mode and sharing. Main thread
 * unless noted. Original game files and existing saves are never changed. */
#pragma once
#include <stdint.h>
#ifdef __OBJC__
#import <UIKit/UIKit.h>

/* Startup, in this order, before guest threads:
 * 1. select_profile: chooses this launch's profile (may ask the safe-mode
 *    question first) and returns its runtime profile directory.
 * 2. prepare_game: returns the folder the runtime should use as the game
 *    folder — the original when no MOD package is on, otherwise a clone with
 *    the packages laid over Data. Never fatal; falls back to the original. */
NSString *skyrim_mods_select_profile(NSString *default_profile_directory);
NSString *skyrim_mods_prepare_game(NSString *game_directory, BOOL arabic_text);
/* Main thread. The benchmark runs only in its own profile. Setup selects it
 * for the next launch, leaving the current profile and its saves in use now. */
BOOL skyrim_mods_benchmark_profile_active(void);
BOOL skyrim_mods_select_benchmark_for_next_launch(void);
/* The next-launch profile has an enabled, recognized Arabic text pack. */
BOOL skyrim_mods_has_arabic_text(void);
/* Configured mesh package settings of the already selected running profile. */
void skyrim_mods_mesh_startup_settings(int *level, int *merge);
/* After prepare_game. Recognize the reviewed Arabic MOD in the effective view. */
unsigned skyrim_mods_arabic_text_status(NSString *game_view);
/* Before preparing plugins, omit the reviewed Arabic pack when the selected
 * text could not be prepared. Reuse the rest of the frozen package order. */
NSString *skyrim_mods_exclude_failed_arabic_text(NSString *game_view);
/* Report the packages in the final view just before handing it to the guest. */
void skyrim_mods_report_mesh_launch(void);
#if defined(SKYRIM_IOS_CLASSIC_SKSE) && defined(SKYRIM_IOS_SKSE_DLL_PROBE)
#include "mod_papyrus_inputs.h"
/* On the startup main thread after skyrim_mobile_prepare_mods succeeds.
 * Eligible only for the opted-in running named profile and its finalized
 * MOD view. The caller releases the snapshots and descriptors. */
int skyrim_mods_acquire_papyrus_inputs(SkyrimPapyrusInputs *inputs);
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
int skyrim_mods_acquire_settings_for_play(SkyrimPapyrusInputs *inputs);
#include "mod_papyrus_calls.h"
/* Record a confirmed startup failure while opening one of the selected APIs. */
void skyrim_mods_note_papyrus_status(SkyrimPapyrusCallStatus status, bool storage);
#endif
#endif
#ifdef SKYRIM_IOS_CLASSIC_SKSE
/* 1 when the feature (a SkyrimFeature value) was chosen in the running profile
 * and passed its launch checks. Fixed after startup; any thread. */
int skyrim_mods_feature_enabled(unsigned feature);
/* Final numeric MOD feature diagnostics, after the guest returns (Classic builds). */
void skyrim_mods_report_features_at_exit(void);
#endif
/* Text for the overlay after startup (nil when nothing to say). */
NSString *skyrim_mods_launch_notice(void);
/* Main thread. The editor reads the next launch's selected profile.
 * Choices carry all stored names (including currently unavailable files).
 * Available names come from the original Data and enabled packages. */
NSDictionary *skyrim_mods_plugin_editor_snapshot(void);
BOOL skyrim_mods_commit_plugin_choices(NSString *profileID, NSArray<NSDictionary *> *expected,
                                       NSArray<NSDictionary *> *rows);
/* Frozen effective choices for this launch, accounting for disabled packages
 * and a safe-mode or failed-deployment fallback. */
BOOL skyrim_mods_manages_plugins(void);
NSArray<NSDictionary *> *skyrim_mods_launch_plugin_choices(void);
void skyrim_mods_plugin_list_failed(void);
void skyrim_mods_no_plugin_loaded(void);
#ifdef SKYRIM_IOS_CLASSIC_SKSE
/* Apply the selected profile's trial once, after guest binding and plugin
 * publication, before any guest code runs. */
BOOL skyrim_mods_prepare_skyui_trial(BOOL skyui_listed, NSString *game_view);
#ifdef SKYRIM_IOS_CLASSIC_PAPYRUSUTIL
/* Seal the registration choice after provider validation, before guest entry. */
BOOL skyrim_mods_start_dll_trial(BOOL settingsPublished);
#endif
#endif
/* Called with the running frame count; marks the launch healthy once. */
void skyrim_mods_frame(uint64_t frames);
#ifdef SKYRIM_IOS_ECE_PRESET_EDIT
BOOL skyrim_mod_ece_shortcut_available(void);
UIViewController *skyrim_mod_ece_setup_controller(void);
UIViewController *skyrim_mod_ece_current_editor(void (^returnToCharacterMenu)(void));
UIViewController *skyrim_mod_ece_presets_controller(void (^returnToCharacterMenu)(void));
#endif
/* Settings > MOD. */
UIViewController *skyrim_mods_hub_controller(void);
/* Reveal a MOD settings row for a search result. No setting is changed. */
UIViewController *skyrim_mods_hub_controller_focusing(NSString *rowIdentifier);
/* Accept a file shared to the app (zip / 7z / rar / MOD list). Any thread. */
void skyrim_mods_import_url(NSURL *url, BOOL security_scoped);

/* Warning when the newest save of the running profile lists plugins that are
 * not loaded now (nil otherwise). Call after the plugin list is prepared. */
NSString *skyrim_mods_save_notice(void);

/* Provided by mobile_ui.m. */
/* Pause the game (same safe path as an inactive app) while a MOD screen or the
 * installer is open, so UIKit has the main thread. Each reason is a flag. */
enum { SKYRIM_MENU_PAUSE_MODS = 1, SKYRIM_MENU_PAUSE_INSTALLER = 2, SKYRIM_MENU_PAUSE_SETTINGS = 4 };
void skyrim_mobile_menu_pause(unsigned reason, int on);
NSArray<NSString *> *skyrim_mobile_loaded_plugins(void);
void skyrim_mobile_show_notice(NSString *text);
UIViewController *skyrim_mobile_plugin_controller(void);
#endif
