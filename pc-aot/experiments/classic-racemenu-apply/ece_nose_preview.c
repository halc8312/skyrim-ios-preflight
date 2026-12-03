/* SPDX-License-Identifier: GPL-3.0-only */
#include "ece_nose_preview.h"

#include <math.h>
#include <string.h>

/* LE x86, arm64 iOS and the hosted test targets are little-endian. */
typedef struct {
    uint32_t name, type, data, capacity, words;
    float scale;
    uint32_t stored, vertices, runs;
} Ordinary;
_Static_assert(sizeof(Ordinary) == 36 && sizeof(float) == 4, "Classic ordinary record extent");

static bool bytes(EceNoseRead read, void *ctx, uint32_t base, void *out, size_t size) {
    return base >= 0x10000 && size && size - 1 <= UINT32_MAX - base && read(ctx, base, out, size);
}

/* Each signed run describes groups of four vertices. Negative runs
 * keep the existing positions and consume no packed deltas. The
 * remaining stored vectors follow the last group without a run. */
static bool step(EceNoseRead read, void *ctx, uint32_t addr, unsigned n, float weight, float *dst) {
    Ordinary r;
    if (!bytes(read, ctx, addr, &r, sizeof r) || (r.type & 255u) || r.vertices != n ||
        !r.stored || r.stored > n || r.runs > n / 4 ||
        r.words != r.stored * 3 + (r.runs + 1) / 2 || (r.capacity & 0x7fffffffu) < r.words ||
        !isfinite(r.scale) || r.scale <= 0.0f) return false;
    uint8_t packed[ECE_NOSE_MAX_VERTICES * 6 + ECE_NOSE_MAX_VERTICES / 4];
    if (!bytes(read, ctx, r.data, packed, r.stored * 6 + r.runs)) return false;
    const float scale = (float)((double)weight * r.scale);
    unsigned in = 0, out = 0;
    for (unsigned i = 0; i <= r.runs; ++i) {
        int count = (int)(r.stored - in);
        if (i < r.runs) {
            const int marker = packed[r.stored * 6 + i];
            count = 4 * (marker < 128 ? marker : marker - 256);
            if (!count) return false;
        }
        if (count < 0) {
            if ((unsigned)-count > n - out) return false;
            out += (unsigned)-count;
            continue;
        }
        if ((unsigned)count > n - out || (unsigned)count > r.stored - in) return false;
        for (int j = 0; j < count; ++j, ++out, ++in) {
            int16_t vector[3];
            memcpy(vector, packed + in * 6, sizeof vector);
            for (unsigned k = 0; k < 3; ++k) {
                float *x = &dst[out * 3 + k];
                *x = (float)((double)*x + (double)vector[k] * scale);
                if (!isfinite(*x)) return false;
            }
        }
    }
    return out == n && in == r.stored;
}

static bool resolved(EceSignedRecord record) {
    return (record.state == ECE_SIGN_VERIFIED_ABSENT && !record.address) ||
           (record.state == ECE_SIGN_PRESENT && record.address >= 0x10000);
}
static bool signed_step(EceNoseRead read, void *ctx, EceSignedRecord r, unsigned n, float w, float *dst) {
    return r.state == ECE_SIGN_VERIFIED_ABSENT || step(read, ctx, r.address, n, w, dst);
}

bool ece_signed_pair_preview(EceNoseRead read, void *ctx, EceSignedRecord down, EceSignedRecord up,
                             uint16_t vertices, float old_value, float new_value, float *positions) {
    if (!read || !positions || !vertices || vertices > ECE_NOSE_MAX_VERTICES ||
        !isfinite(old_value) || !isfinite(new_value) ||
        fabsf(old_value) > 1.0f || fabsf(new_value) > 1.0f ||
        !resolved(down) || !resolved(up) || (up.address && up.address == down.address)) return false;
    for (unsigned i = 0; i < 3u * vertices; ++i)
        if (!isfinite(positions[i])) return false;
    if (!up.address && !down.address) return true;
    float next[3 * ECE_NOSE_MAX_VERTICES];
    const size_t size = 3u * vertices * sizeof(float);
    memcpy(next, positions, size);
    /* Crossing zero removes the old named morph first. A literal zero
     * target bypasses the ordinary 0.01 deadband in the stock setter. */
    if (new_value == 0.0f || (old_value < 0.0f && new_value > 0.0f) ||
        (old_value > 0.0f && new_value < 0.0f)) {
        if (!signed_step(read, ctx, old_value < 0.0f ? down : up, vertices, -fabsf(old_value), next))
            return false;
        old_value = 0.0f;
    }
    const float delta = (float)((double)fabsf(new_value) - fabsf(old_value));
    if (fabsf(delta) > 0.01f &&
        !signed_step(read, ctx, new_value > 0.0f ? up : down, vertices, delta, next)) return false;
    memcpy(positions, next, size);
    return true;
}

/* The live Nose Height check retains its original both-or-neither rule. */
bool ece_nose_preview(EceNoseRead read, void *ctx, uint32_t down, uint32_t up,
                      uint16_t vertices, float old_value, float new_value, float *positions) {
    if (!!up != !!down) return false;
    const EceSignState state = down ? ECE_SIGN_PRESENT : ECE_SIGN_VERIFIED_ABSENT;
    return ece_signed_pair_preview(read, ctx, (EceSignedRecord){state, down},
                                   (EceSignedRecord){state, up}, vertices, old_value, new_value, positions);
}
