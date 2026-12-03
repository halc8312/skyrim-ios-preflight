/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>

enum { ECE_PICK_PARTS = 6 };
typedef struct { double x, y; } EcePreviewPoint;
typedef struct { float depth; unsigned triangle; } EceFaceOrder;
typedef struct { float score[ECE_PICK_PARTS]; } EceVertexInfluence;

/* The renderer supplies its authenticated mesh topology and the same sorted
 * triangle sequence it painted. The first visible triangle owns the tap,
 * including a visible triangle which has no editable region. */
static inline int ece_preview_pick(EcePreviewPoint tap, const EcePreviewPoint *points,
    const EceFaceOrder *order, size_t triangles, const uint16_t *indices, const EceVertexInfluence *influences) {
    for (size_t i = triangles; i > 0; --i) {
        const uint16_t *v = indices + 3 * order[i-1].triangle;
        EcePreviewPoint a = points[v[0]], b = points[v[1]], c = points[v[2]];
        double den = (b.y-c.y)*(a.x-c.x) + (c.x-b.x)*(a.y-c.y);
        if (fabs(den) <= 0.000001) continue;
        double wa = ((b.y-c.y)*(tap.x-c.x) + (c.x-b.x)*(tap.y-c.y)) / den;
        double wb = ((c.y-a.y)*(tap.x-c.x) + (a.x-c.x)*(tap.y-c.y)) / den;
        double wc = 1-wa-wb;
        if (wa < 0 || wb < 0 || wc < 0) continue;
        /* Squared, normalized displacement. Ignore regions less than 5% of
         * the peak change in every available slider direction. */
        double largest = 0.0025;
        int selected = -1;
        for (int p = 0; p < ECE_PICK_PARTS; ++p) {
            double score = wa*influences[v[0]].score[p] + wb*influences[v[1]].score[p] + wc*influences[v[2]].score[p];
            if (score > largest) { selected = p; largest = score; }
        }
        return selected;
    }
    return -1;
}
