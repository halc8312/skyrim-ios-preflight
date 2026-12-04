/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
struct CPU;
/* Game thread, outside the scene lock. Free *bytes on success. */
int skyrim_ece_read_head_asset(struct CPU *cpu, const char *model_path,
                               size_t limit, uint8_t **bytes, size_t *length);
#ifdef __cplusplus
}
#endif
