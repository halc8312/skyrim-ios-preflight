/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>
#include <stdint.h>

struct CPU;

/* A single invocation of the private FaceGen part visitor. Addresses are
 * borrowed for this call only; they do not identify a slot or saved game.
 * The caller has to establish the player/face, resource provenance and a
 * disjoint, writable, guest-private encoded record before calling. */
typedef struct {
    struct CPU *cpu;
    uint32_t actor, face, part, geometry, model_data, tri, record, name, replacement;
    unsigned vertices;
    bool consumed;
} EceVertexVisit;

/* Uses the ordinary guest thiscall entry stack for the stock part visitor.
 * Invoking the unmodified stock visitor remains independent of this path.
 * consumed means the selector handed the record to the stock vertex routine,
 * not that the renderer published the edited face. */
void ece_vertex_visit_part(struct CPU *, EceVertexVisit *);
