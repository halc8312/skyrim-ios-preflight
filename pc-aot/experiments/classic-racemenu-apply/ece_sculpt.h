/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "ece_slot_vertices.h"

typedef enum { ECE_SCULPT_CUBIC, ECE_SCULPT_LINEAR, ECE_SCULPT_FLAT } EceSculptFalloff;
enum { ECE_SCULPT_MAX_AREA = 31 };
typedef struct { unsigned count; int16_t mirror[ECE_VERTEX_IDS]; } EceSculptMap;
typedef struct EceSculptStroke {
    unsigned count;
    struct { uint16_t id; bool mirrored; double weight; } hits[ECE_VERTEX_IDS];
} EceSculptStroke;

/* Use the signed LE commonTri_vertexList as supplied by the active profile.
 * Directional mirror assignments in this file are not transitive. */
bool ece_sculpt_map(const uint8_t *table,size_t length,EceVertexModel model,EceSculptMap *out);
/* Positions must be the current head in original vertex order, in model units.
 * Freeze the stroke at touch-down so motion events cannot move its center. */
bool ece_sculpt_stroke(const EceSculptMap *map,const float *xyz,size_t components,unsigned selected,
                       unsigned area,EceSculptFalloff mode,bool mirror,EceSculptStroke *out);
void ece_sculpt_apply(const EceSculptStroke *stroke,const EceSlotVertices *original,
                      unsigned axis,int delta,EceSlotVertices *draft);
