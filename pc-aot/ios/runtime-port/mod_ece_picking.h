/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>

enum { ECE_PICK_PARTS = 6 };
typedef struct { double x, y; } EcePreviewPoint;
typedef struct { float depth; unsigned triangle; } EceFaceOrder;
typedef struct { float score[ECE_PICK_PARTS]; } EceVertexInfluence;

/* The renderer supplies the authenticated topology and the exact sorted
 * triangle sequence it painted. A visible triangle always owns its tap,
 * even when it supplies no editable region or vertex. */
static inline const uint16_t *ece_preview_visible_triangle(EcePreviewPoint tap, const EcePreviewPoint *points,
    const EceFaceOrder *order, size_t triangles, const uint16_t *indices, double weights[3]) {
    if (!isfinite(tap.x) || !isfinite(tap.y)) return NULL;
    for (size_t i = triangles; i > 0; --i) {
        const uint16_t *v = indices + 3 * order[i-1].triangle;
        EcePreviewPoint a = points[v[0]], b = points[v[1]], c = points[v[2]];
        double den = (b.y-c.y)*(a.x-c.x) + (c.x-b.x)*(a.y-c.y);
        if (fabs(den) <= 0.000001) continue;
        double wa = ((b.y-c.y)*(tap.x-c.x) + (c.x-b.x)*(tap.y-c.y)) / den;
        double wb = ((c.y-a.y)*(tap.x-c.x) + (a.x-c.x)*(tap.y-c.y)) / den;
        double wc = 1-wa-wb;
        if (wa < 0 || wb < 0 || wc < 0) continue;
        weights[0] = wa; weights[1] = wb; weights[2] = wc;
        return v;
    }
    return NULL;
}

static inline int ece_preview_pick(EcePreviewPoint tap, const EcePreviewPoint *points,
    const EceFaceOrder *order, size_t triangles, const uint16_t *indices, const EceVertexInfluence *influences) {
    double weights[3];
    const uint16_t *v = ece_preview_visible_triangle(tap, points, order, triangles, indices, weights);
    if (!v) return -1;
    /* Squared, normalized displacement. Ignore regions less than 5% of
     * the peak change in every available slider direction. */
    double largest = 0.0025;
    int selected = -1;
    for (int p = 0; p < ECE_PICK_PARTS; ++p) {
        double score = weights[0]*influences[v[0]].score[p] + weights[1]*influences[v[1]].score[p] +
                       weights[2]*influences[v[2]].score[p];
        if (score > largest) { selected = p; largest = score; }
    }
    return selected;
}

static inline int ece_preview_pick_vertex(EcePreviewPoint tap, const EcePreviewPoint *points,
    const EceFaceOrder *order, size_t triangles, const uint16_t *indices, unsigned editable_vertices) {
    double weights[3];
    const uint16_t *v = ece_preview_visible_triangle(tap, points, order, triangles, indices, weights);
    if (!v) return -1;
    double closest = HUGE_VAL;
    int selected = -1;
    for (unsigned i = 0; i < 3; ++i) {
        if (v[i] >= editable_vertices) continue;
        double dx = points[v[i]].x - tap.x, dy = points[v[i]].y - tap.y;
        double distance = dx*dx + dy*dy;
        if (distance < closest || (distance == closest && (int)v[i] < selected)) {
            selected = v[i];
            closest = distance;
        }
    }
    return selected;
}
