/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_racemenu_preset.h"
#include "mod_ece_slot.h"
#include <assert.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* argv[1] file; prints status unapplied presets... morph[1] */
int main(int argc, char **argv) {
    if (argc != 2 && argc != 3) return 2;
    const char *numeric = getenv("SKYRIM_TEST_DECIMAL_LOCALE");
    if (numeric && !setlocale(LC_NUMERIC, numeric)) return 77;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    char *buf = malloc(SKYRIM_RACEMENU_PRESET_LIMIT + 64);
    size_t n = fread(buf, 1, SKYRIM_RACEMENU_PRESET_LIMIT + 64, f);
    fclose(f);
    SkyrimRaceMenuPreset sentinel, out;
    memset(&sentinel, 0x5a, sizeof sentinel);
    out = sentinel;
    int status = skyrim_racemenu_preset_parse(buf, n, &out);
    if (numeric) {
        assert(!strcmp(localeconv()->decimal_point, ","));
        setlocale(LC_NUMERIC, "C"); /* Keep fixture output comparable. */
    }
    if (status && memcmp(&out, &sentinel, sizeof out)) return 3; /* outputs untouched on failure */
    if (argc == 3) {
        if (strcmp(argv[2], "--stock-slot") || status) return 4;
        char slot[SKYRIM_ECE_NORD_SLOT_CAPACITY], original[sizeof slot];
        memset(slot, 0x5a, sizeof slot);
        memcpy(original, slot, sizeof slot);
        size_t length = 777;
        const uint32_t unverified[] = {0x13740, 0x13745, 0x88794, 0x04002894, 0x01013746, 0};
        for (unsigned i = 0; i < sizeof unverified / sizeof *unverified; ++i) {
            assert(skyrim_ece_slot_from_stock(unverified[i], true, out.morphs, 18, slot, sizeof slot,
                                              &length) == SKYRIM_ECE_SLOT_BAD_EDIT);
            assert(!memcmp(slot, original, sizeof slot));
        }
        assert(skyrim_ece_nord_slot_from_stock(true, out.morphs, 19, slot, sizeof slot, &length) == SKYRIM_ECE_SLOT_BAD_EDIT);
        assert(length == 777 && !memcmp(slot, original, sizeof slot));
        SkyrimEceSlotStatus result = skyrim_ece_nord_slot_from_stock(true, out.morphs, 18, slot, 1, &length);
        assert(result != SKYRIM_ECE_SLOT_OK && length == 777 && !memcmp(slot, original, sizeof slot));
        result = skyrim_ece_nord_slot_from_stock(true, out.morphs, 18, slot, sizeof slot, &length);
        if (result != SKYRIM_ECE_SLOT_OK) {
            assert(length == 777 && !memcmp(slot, original, sizeof slot));
            free(buf);
            return 5;
        }
        assert(fwrite(slot, 1, length, stdout) == length);
        free(buf);
        return 0;
    }
    printf("%d", status);
    if (!status) {
        printf(" %u %u %u %u %u %.9g %.9g", out.unapplied, out.presets[0], out.presets[1], out.presets[2], out.presets[3],
               (double)out.morphs[SKYRIM_RACEMENU_NOSE_HEIGHT], (double)out.morphs[18]);
    }
    printf("\n");
    free(buf);
    return 0;
}
