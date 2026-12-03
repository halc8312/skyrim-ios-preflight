/* SPDX-License-Identifier: GPL-3.0-only
 * The host test sends borrowed inputs over stdin and consumes previews in
 * memory. No TRI, game data or generated positions are written to disk. */
#include "ece_extra_preview.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static EceExtraBytes receive(void) {
    uint32_t count;
    assert(fread(&count, 4, 1, stdin) == 1 && count <= ECE_EXTRA_TRI_LIMIT);
    uint8_t *buf = count ? malloc(count) : NULL;
    assert(!count || (buf && fread(buf, 1, count, stdin) == count));
    return (EceExtraBytes){buf, count};
}

static void subset(const EceExtraInput *input, int human, int argc, char **argv) {
    uint16_t requested[ECE_HUMAN_PAIRS + 1];
    size_t count = (size_t)argc;
    assert(count <= ECE_HUMAN_PAIRS + 1);
    for (size_t i = 0; i < count; ++i) requested[i] = (uint16_t)strtoul(argv[i], NULL, 10);
    const uint16_t *ids = count ? requested : ece_extra_covered;
    if (!count && !human) count = ECE_EXTRA_COVERED;
    EceExtraBytes slot = receive();
    enum { CAP = 3 * ECE_EXTRA_VERTICES };
    double xyz[CAP + 1], old[CAP + 1];
    EceHumanSummary output, previous;
    memset(xyz, 0xA5, sizeof xyz); memcpy(old, xyz, sizeof xyz);
    memset(&output, 0xE7, sizeof output); memcpy(&previous, &output, sizeof output);
    EceExtraStatus status = human ? ece_extra_human_preview(input, slot, ids, count, xyz, CAP, &output)
                                 : ece_extra_subset_preview(input, slot, ids, count, xyz, CAP, &output.total);
    printf("%d\n", (int)status);
    if (status != ECE_EXTRA_OK) {
        assert(!memcmp(old, xyz, sizeof xyz) && !memcmp(&previous, &output, sizeof output));
    } else {
        EceExtraSummary info = output.total;
        const size_t used = 3 * info.vertices;
        assert(used <= CAP && !memcmp(old + used, xyz + used, (CAP + 1 - used) * sizeof *xyz));
        printf("%u %u %u %u %u %u %u %u\n", (unsigned)info.vertices, (unsigned)info.moved,
               (unsigned)info.selected, (unsigned)info.selected_nonzero, (unsigned)info.omitted,
               (unsigned)info.omitted_nonzero, (unsigned)info.unsupported, (unsigned)info.unsupported_nonzero);
        if (human) {
            for (unsigned i = 0; i < ECE_HUMAN_GROUPS; ++i)
                printf("%u %u\n", (unsigned)output.rows[i], (unsigned)output.nonzero[i]);
        }
        assert(fwrite(xyz, sizeof *xyz, used, stdout) == used);
        if (human) {
            assert(ece_extra_human_preview(input, slot, ids, count, xyz, used - 1, &output) == ECE_EXTRA_LIMIT);
            assert(ece_extra_human_preview(input, slot, ids, count, xyz, CAP, (EceHumanSummary *)slot.bytes)
                   == ECE_EXTRA_INVALID);
        } else {
            assert(ece_extra_subset_preview(input, slot, ids, 0, xyz, CAP, &info) == ECE_EXTRA_INVALID);
            assert(ece_extra_subset_preview(input, slot, ids, count, xyz, used - 1, &info) == ECE_EXTRA_LIMIT);
            assert(ece_extra_subset_preview(input, slot, ids, count, xyz, CAP, (EceExtraSummary *)slot.bytes)
                   == ECE_EXTRA_INVALID);
        }
    }
    free((void *)slot.bytes);
}

int main(int argc, char **argv) {
#ifdef _WIN32
    assert(_setmode(_fileno(stdin), _O_BINARY) != -1);
    assert(_setmode(_fileno(stdout), _O_BINARY) != -1);
#endif
    assert(argc >= 2);
    if (!strcmp(argv[1], "groups")) {
        for (int id = 0; id <= 65535; ++id) {
            EceHumanGroup group = ece_extra_human_group(id);
            if (group != ECE_HUMAN_UNKNOWN) printf("%d %d\n", id, (int)group);
        }
        assert(ece_extra_human_group(-92) == ECE_HUMAN_NEGATIVE);
        return 0;
    }
    EceExtraInput input = {.ini = receive()};
    for (unsigned i = 0; i < ECE_EXTRA_SOURCES; ++i) input.head[i] = receive();
    int human = !strcmp(argv[1], "human");
    if (!strcmp(argv[1], "subset") || human) {
        subset(&input, human, argc - 2, argv + 2);
        goto done;
    }
    assert(argc >= 3 && argc % 2 == 1);
    enum { CAP = 3 * ECE_EXTRA_VERTICES };
    double xyz[CAP + 1], old[CAP + 1];
    EceExtraInfo info, previous;
    memset(xyz, 0xA5, sizeof xyz);
    memset(&info, 0xE7, sizeof info);
    for (int arg = 1; arg < argc; arg += 2) {
        unsigned id = (unsigned)strtoul(argv[arg], NULL, 10);
        double value = strtod(argv[arg + 1], NULL);
        memcpy(old, xyz, sizeof xyz);
        memcpy(&previous, &info, sizeof info);
        EceExtraStatus status = ece_extra_head_preview(&input, id, value, xyz, CAP, &info);
        printf("%d\n", (int)status);
        if (status != ECE_EXTRA_OK) {
            assert(!memcmp(old, xyz, sizeof xyz) && !memcmp(&previous, &info, sizeof info));
            continue;
        }
        const size_t used = 3 * info.vertices;
        assert(used <= CAP && !memcmp(old + used, xyz + used, (CAP + 1 - used) * sizeof *xyz));
        printf("%u %u %u %u %s %s %s\n", (unsigned)info.vertices, (unsigned)info.moved,
               (unsigned)info.left_record, (unsigned)info.right_record, info.label, info.left, info.right);
        assert(fwrite(xyz, sizeof *xyz, used, stdout) == used);
        if (arg == 1) {
            assert(ece_extra_head_preview(&input, id, value, xyz, used - 1, &info) == ECE_EXTRA_LIMIT);
            assert(ece_extra_head_preview(&input, id, value, xyz, CAP, (EceExtraInfo *)xyz) == ECE_EXTRA_INVALID);
            assert(ece_extra_head_preview(&input, id, value, (double *)input.head[0].bytes, CAP, &info)
                   == ECE_EXTRA_INVALID);
            EceExtraInput invalid = input;
            invalid.head[0].length = ECE_EXTRA_TRI_LIMIT + 1;
            assert(ece_extra_head_preview(&invalid, id, value, xyz, CAP, &info) == ECE_EXTRA_LIMIT);
        }
    }
done:
    assert(getchar() == EOF);
    for (unsigned i = 0; i < ECE_EXTRA_SOURCES; ++i) free((void *)input.head[i].bytes);
    free((void *)input.ini.bytes);
    return 0;
}
