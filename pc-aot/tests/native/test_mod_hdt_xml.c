/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_hdt_xml.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    int detail = argc > 1 && !strcmp(argv[1], "--bindings");
    if (detail) { ++argv; --argc; }
    size_t provider = SIZE_MAX, size = 0;
    unsigned char *data = NULL;
    int found = skyrim_hdt_default_xml_read((const char *const *)(argv + 1), (size_t)(argc - 1),
                                             &provider, &data, &size);
    SkyrimHdtSystem system = {0};
    SkyrimHdtXmlStatus status = skyrim_hdt_xml_system(data, size, &system);
    printf("%d %d %u %u %zu\n", found, (int)status, system.bodies, system.constraints,
           provider == SIZE_MAX ? 0 : provider + 1);
    if (detail && system.bindings_known) {
        SkyrimHdtSkeleton result[2];
        skyrim_hdt_inspect_skeletons(&system, (const char *const *)(argv + 1), (size_t)(argc - 1), true, result);
        for (unsigned i = 0; i < system.bodies; ++i)
            printf("body %s %u %u\n", system.names[i], result[0].hits[i], result[1].hits[i]);
        for (unsigned i = 0; i < system.constraints; ++i)
            printf("pair %u %u\n", system.endpoints[i][0], system.endpoints[i][1]);
        for (unsigned i = 0; i < 2; ++i)
            printf("skeleton %u %u %u %u %u\n", i, (unsigned)result[i].source,
                   (unsigned)result[i].inspected, result[i].matched_bodies, result[i].matched_pairs);
    }
    free(data);
    return 0;
}
