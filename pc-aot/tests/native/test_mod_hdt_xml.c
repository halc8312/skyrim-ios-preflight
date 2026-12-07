/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_hdt_xml.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void show_centers(const SkyrimHdtSystem *system, const SkyrimHdtMassCenters *centers) {
    printf("centers %u\n", (unsigned)centers->known);
    if (!centers->known) return;
    /* Different translations, rotations and scales expose transposing the
     * transform, swapping the L/R frames, and scaling the world origin. */
    const SkyrimSkeletonPose frames[] = {
        {{{0,-1,0},{1,0,0},{0,0,1}}, {10,20,30}, 1.5f},
        {{{1,0,0},{0,0,-1},{0,1,0}}, {-40,50,60}, 0.75f}
    };
    for (unsigned i = 0; i < system->bodies; ++i) {
        const float *local = centers->local[i];
        SkyrimHdtBodyStart placed;
        assert(skyrim_hdt_place_mass_center(&frames[i%2], local, &placed));
        printf("center %u", i);
        for (unsigned j = 0; j < 3; ++j) printf(" %.9g", (double)local[j]);
        for (unsigned j = 0; j < 3; ++j) printf(" %.9g", (double)placed.origin[j]);
        for (unsigned j = 0; j < 3; ++j) printf(" %.9g", (double)placed.center[j]);
        puts("");
    }
}

static void check_invalid_frames(void) {
    const float local[] = {1, 2, -3}, nan_center[] = {1, NAN, -3};
    const SkyrimSkeletonPose invalid[] = {
        {{{-1,0,0},{0,1,0},{0,0,1}}, {10,20,30}, 1}, // Reflection.
        {{{1,0.5f,0},{0,1,0},{0,0,1}}, {10,20,30}, 1}, // Shear.
        {{{0,-1,0},{1,0,0},{0,0,1}}, {10,20,30}, 0},
        {{{0,-1,0},{1,0,0},{0,0,1}}, {10,INFINITY,30}, 1},
        {{{0,-1,0},{1,0,0},{0,0,NAN}}, {10,20,30}, 1}
    };
    const SkyrimSkeletonPose valid = {{{1,0,0},{0,1,0},{0,0,1}}, {10,20,30}, 1};
    SkyrimHdtBodyStart result = {{2,3,5},{7,11,13}}, before = result;
    for (unsigned i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        assert(!skyrim_hdt_place_mass_center(&invalid[i], local, &result));
        assert(!memcmp(&result, &before, sizeof result));
    }
    assert(!skyrim_hdt_place_mass_center(&valid, nan_center, &result));
    assert(!memcmp(&result, &before, sizeof result));
}

int main(int argc, char **argv) {
    int detail = argc > 1 && !strcmp(argv[1], "--bindings");
    int centers_mode = argc > 1 && !strcmp(argv[1], "--centers");
    int starts_mode = argc > 1 && !strcmp(argv[1], "--starts");
    int diagnostics = argc > 1 && !strcmp(argv[1], "--diagnostics");
    if (detail || centers_mode || starts_mode || diagnostics) { ++argv; --argc; }
    size_t provider = SIZE_MAX, size = 0;
    unsigned char *data = NULL;
    int found = skyrim_hdt_default_xml_read((const char *const *)(argv + 1), (size_t)(argc - 1),
                                             &provider, &data, &size);
    SkyrimHdtSystem system = {0};
    SkyrimHdtMassCenters centers;
    SkyrimHdtXmlStatus status = (centers_mode || starts_mode || diagnostics) ? skyrim_hdt_xml_mass_centers(data, size, &system, &centers)
                                             : skyrim_hdt_xml_system(data, size, &system);
    printf("%d %d %u %u %zu\n", found, (int)status, system.bodies, system.constraints,
           provider == SIZE_MAX ? 0 : provider + 1);
    if (centers_mode) {
        check_invalid_frames();
        show_centers(&system, &centers);
    }
    if (diagnostics) {
        SkyrimHdtSkeleton result[2];
        if (system.bindings_known)
            skyrim_hdt_inspect_skeletons(&system, (const char *const *)(argv + 1), (size_t)(argc - 1), true,
                                         &centers, result);
        skyrim_hdt_log_inspection(found, status, &system, result);
    }
    if ((detail || starts_mode) && system.bindings_known) {
        SkyrimHdtSkeleton result[2];
        skyrim_hdt_inspect_skeletons(&system, (const char *const *)(argv + 1), (size_t)(argc - 1), true,
                                     starts_mode ? &centers : NULL, result);
        for (unsigned i = 0; i < system.bodies; ++i)
            printf("body %s %u %u\n", system.names[i], result[0].hits[i], result[1].hits[i]);
        for (unsigned i = 0; i < system.constraints; ++i)
            printf("pair %u %u\n", system.endpoints[i][0], system.endpoints[i][1]);
        for (unsigned i = 0; i < 2; ++i)
            printf("skeleton %u %u %u %u %u\n", i, (unsigned)result[i].source,
                   (unsigned)result[i].inspected, result[i].matched_bodies, result[i].matched_pairs);
        if (starts_mode) {
            for (unsigned sex = 0; sex < 2; ++sex) {
                printf("starts %u %u\n", sex, (unsigned)result[sex].starts_known);
                if (!result[sex].starts_known) continue;
                for (unsigned i = 0; i < HDT_DEFAULT_BODY_COUNT; ++i) {
                    const SkyrimHdtBodyStart *start = &result[sex].starts[i];
                    printf("start %u %u", sex, i);
                    for (unsigned j = 0; j < 3; ++j) printf(" %.9g", (double)start->origin[j]);
                    for (unsigned j = 0; j < 3; ++j) printf(" %.9g", (double)start->center[j]);
                    puts("");
                }
            }
        }
    }
    free(data);
    return 0;
}
