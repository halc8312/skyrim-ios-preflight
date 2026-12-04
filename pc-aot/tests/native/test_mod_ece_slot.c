/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_slot.h"
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int named(unsigned id) { return id>=51 && id<=54 ? (int)(id-51) : -1; }

int main(int argc, char **argv) {
    assert(argc == 2 || (argc == 3 && (!strcmp(argv[2], "stock") || !strncmp(argv[2],"tokens",6))));
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    char *bytes = malloc(SKYRIM_ECE_SLOT_LIMIT + 1);
    if (!bytes) { fclose(f); return 2; }
    size_t length = fread(bytes, 1, SKYRIM_ECE_SLOT_LIMIT + 1, f);
    bool failed = ferror(f) != 0;
    fclose(f);
    if (failed) { free(bytes); return 2; }
    if (argc == 3 && !strncmp(argv[2],"tokens",6)) {
        SkyrimEceSlotToken rows[4];
        unsigned result=(!strcmp(argv[2],"tokens2")) ?
            skyrim_ece_slot_tokens_scaled(bytes,length,named,rows,4,2,NULL) :
            skyrim_ece_slot_tokens(bytes,length,named,rows,4);
        printf("%u",result);
        for (unsigned i=0;i<4;++i)
            printf(" %zu %zu %.7g %u",rows[i].offset,rows[i].length,rows[i].value,rows[i].editable);
        printf("\n");
        free(bytes);
        return 0;
    }
    float value = 123.f;
    SkyrimEceSlotStatus status = argc == 3 ? skyrim_ece_slot_stock_nose_height(bytes, length, &value)
                                           : skyrim_ece_slot_read_nose_height(bytes, length, &value);
    free(bytes);
    assert(status == SKYRIM_ECE_SLOT_OK || value == 123.f);
    printf("%u %.9g\n", (unsigned)status, value);
    return 0;
}
