/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SKYRIM_ECE_HEAD_FOLDER "ECE Exports"
enum { SKYRIM_ECE_HEAD_NAME_CAP = 32 };
/* Publish a complete, already verified LE head mesh inside the supplied
 * profile. Returns errno or zero and the newly created leaf name. */
int skyrim_ece_write_head_nif(int profile_directory, const void *bytes, size_t size,
                              char name[SKYRIM_ECE_HEAD_NAME_CAP]);

#ifdef __cplusplus
}
#endif
