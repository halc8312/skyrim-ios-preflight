/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_hdt_xml.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    size_t provider = SIZE_MAX, size = 0;
    unsigned char *data = NULL;
    int found = skyrim_hdt_default_xml_read((const char *const *)(argv + 1), (size_t)(argc - 1),
                                             &provider, &data, &size);
    SkyrimHdtSystem system = {0};
    SkyrimHdtXmlStatus status = skyrim_hdt_xml_system(data, size, &system);
    printf("%d %d %u %u %zu\n", found, (int)status, system.bodies, system.constraints,
           provider == SIZE_MAX ? 0 : provider + 1);
    free(data);
    return 0;
}
