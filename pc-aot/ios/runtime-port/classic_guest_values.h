/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

/* Guest memory is the runtime's 4 GiB reservation; its low 64 KiB is inaccessible. */
static inline bool classic_guest_range(uint32_t address, size_t length) {
    return address >= 0x10000u && length && length <= UINT64_C(0x100000000) - address;
}

static inline bool classic_guest_read(void *context, CPU *c, uint32_t address, void *bytes, size_t length) {
    (void)context; (void)c;
    if (!classic_guest_range(address, length)) return false;
    memcpy(bytes, MEM + address, length);
    return true;
}

static inline bool classic_guest_copy_string(void *context, CPU *c, uint32_t address, char *text, size_t capacity) {
    (void)context; (void)c;
    if (!capacity || !classic_guest_range(address, 1)) return false;
    for (size_t i = 0; i < capacity && classic_guest_range(address, i + 1); ++i) {
        text[i] = (char)MEM[address + i];
        if (!text[i]) return true;
    }
    return false;
}

static inline bool classic_uptime(uint32_t *out) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return false;
    *out = (uint32_t)((uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000);
    return true;
}
