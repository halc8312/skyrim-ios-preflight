/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "ece_tri_lease.h"

/* Isolated, opt-in adapter for the pinned Classic lift. Requires the
 * original menu owner with a spilled CPU, a real mapped-memory reader
 * and a stable guest stack, service, head layout and path. Call begin
 * once, use lookup/release inside ece_tri_lease_visit, then ALWAYS end.
 * Lookup can populate the resource cache. No FaceGen visitor is invoked. */
bool ece_tri_stock_begin(struct CPU *cpu, EceNoseRead read, void *context);
uint32_t ece_tri_stock_lookup(struct CPU *cpu, uint32_t path, uint16_t vertices);
bool ece_tri_stock_current(struct CPU *cpu);
bool ece_tri_stock_release(struct CPU *cpu, uint32_t entry);

/* Normal completion has no outstanding references. On earlier failure
 * drain remaining references in reverse only if original owner and
 * identities are valid. Unsafe cleanup leaves the scope blocked for an
 * explicit retry. A failed visit is never reported as success. */
bool ece_tri_stock_end(struct CPU *cpu);
/* After a failed end, the owning thread must distinguish an invalid
 * visit whose references drained from a scope still awaiting cleanup. */
bool ece_tri_stock_active(void);
