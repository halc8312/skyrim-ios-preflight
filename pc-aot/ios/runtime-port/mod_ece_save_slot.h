/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Export the player base's 18 signed stock face values from a stable, open
 * Skyrim LE 1.9.32 regular save. The caller owns the descriptor and its
 * position is unchanged. A buffer of this size includes the trailing NUL.
 * On success length excludes that NUL. On failure neither output changes.
 * The ECE 1.59 slot uses six decimal places, which can round a binary32.
 * It contains no identifying information, head parts or custom morphs.
 *
 * ENODATA: player/face/shape not recorded. ENOTSUP: unsupported edition,
 * layout or unnormalized slider. EINVAL: malformed/ambiguous save or bad
 * arguments. E2BIG: resource limit. ENOSPC: output buffer too small.
 * ESTALE: file changed during inspection. I/O failures preserve errno. */
enum { SKYRIM_ECE_SAVE_SLOT_CAPACITY = 512 };
int skyrim_ece_slot_from_save(int fd, char *output, size_t capacity, size_t *length);
/* Include the save header's race editor ID and sex as ECE comment lines for
 * selecting a preview topology. This describes the saved character only.
 * Unknown values never authorize previewing or applying a particular head. */
int skyrim_ece_editor_slot_from_save(int fd, char *output, size_t capacity, size_t *length);

#ifdef __cplusplus
}
#endif
