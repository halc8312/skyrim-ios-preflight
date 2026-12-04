/* SPDX-License-Identifier: GPL-3.0-only */
#define _POSIX_C_SOURCE 200809L
#include "mod_ece_save_slot.h"
#include "mod_ece_slot.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *mode;
static int reads;

/* Only the unit-test build redirects the production translation unit's
 * pread here. Never opens a save for writing. */
ssize_t fixture_pread(int fd, void *out, size_t n, off_t offset) {
    if (reads++ == 0) {
        if (!strcmp(mode, "interrupt")) { errno = EINTR; return -1; }
        if (!strcmp(mode, "io-error")) { errno = EIO; return -1; }
        if (!strcmp(mode, "synchronize")) {
            puts("READING");
            fflush(stdout);
            if (getchar() != 'g') { errno = EIO; return -1; }
        }
    }
    if (!strcmp(mode, "short-reads") && n > 5) n = 5;
    return pread(fd, out, n, offset);
}

int main(int argc, char **argv) {
    assert(argc == 4);
    size_t capacity = (size_t)strtoul(argv[2], NULL, 10);
    mode = argv[3];
    enum { BUFFER = SKYRIM_ECE_SAVE_SLOT_CAPACITY };
    assert(capacity <= BUFFER);
    char output[BUFFER + 2];
    memset(output, 0x5a, sizeof output);
    size_t length = SIZE_MAX;
    int fd = open(argv[1], O_RDONLY | O_NONBLOCK);
    assert(fd >= 0);
    off_t initial = lseek(fd, 3, SEEK_SET);
    int error = !strcmp(mode, "editor")
        ? skyrim_ece_editor_slot_from_save(fd, output + 1, capacity, &length)
        : skyrim_ece_slot_from_save(!strcmp(mode, "bad-fd") ? -1 : fd, output + 1, capacity, &length);
    assert(lseek(fd, 0, SEEK_CUR) == initial);
    assert(!close(fd));
    printf("%d\n", error);
    size_t first_unused = 0;
    if (!error) {
        assert(length < capacity && output[length + 1] == 0 && output[0] == 0x5a);
        SkyrimEceStockFace parsed;
        float height = 0;
        assert(skyrim_ece_slot_face_preview(output + 1, length, &parsed) == SKYRIM_ECE_SLOT_OK);
        assert(parsed.present == (1u << SKYRIM_ECE_STOCK_FIELDS) - 1 && !parsed.other_rows);
        assert(skyrim_ece_slot_stock_nose_height(output + 1, length, &height) == SKYRIM_ECE_SLOT_OK);
        assert(!memcmp(&height, &parsed.value[1], sizeof height));
        assert(fwrite(output + 1, 1, length, stdout) == length);
        first_unused = length + 2;
    } else assert(length == SIZE_MAX);
    for (size_t i = first_unused; i < sizeof output; ++i) assert(output[i] == 0x5a);
    return 0;
}
