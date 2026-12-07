/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Horizontal RGB LUT: red across each tile, green down, blue across tiles.
 * When pixels is NULL, read only the PNG header. On a successful full read,
 * the caller owns the returned RGBA bytes and releases them with free(). */
bool skyrim_enb_read_lut(const char *preset, const char *relative, unsigned *edge, uint8_t **pixels);

/* Publish before creating the first swapchain. The blitter takes a copy. */
bool skyrim_dxvk_configure_lut(unsigned edge, const uint8_t *rgba);

#ifdef __cplusplus
}
#endif
