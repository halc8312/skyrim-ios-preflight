/* SPDX-License-Identifier: GPL-3.0-only */
/* Authored stacks and images only. The scenario lines printed to stdout are fed to
 * the real analyzer by tests/test_cpu_sample.py. */
#include "cpu_sample_core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint64_t stack_memory[64] __attribute__((aligned(16)));
#define LO ((uint64_t)(uintptr_t)&stack_memory[0])
#define HI ((uint64_t)(uintptr_t)&stack_memory[64])
#define AT(i) ((uint64_t)(uintptr_t)&stack_memory[i])

static void set_images(void) {
    CpuSampleImage list[3];
    memset(list, 0, sizeof list);
    list[0] = (CpuSampleImage){0x200000000ull, 0x1000000, {0x4c,0x4c,0x44,0x68,0x55,0x55,0x31,0x44,0xa1,0x0b,0x79,0x81,0x85,0xd8,0x69,0x8a}};
    list[1] = (CpuSampleImage){0x300000000ull, 0x100000, {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16}};
    list[2] = (CpuSampleImage){0x400000000ull, 0x200000000ull, {0}};   /* too large for an offset */
    assert(cpu_sample_set_images(list, 3) == 2);
}

static void resolve_boundaries(void) {
    unsigned index;
    uint64_t offset;
    assert(cpu_sample_resolve(0x200000000ull, &index, &offset) && index == 0 && offset == 0);
    assert(cpu_sample_resolve(0x200000000ull + 0xFFFFFF, &index, &offset) && index == 0 && offset == 0xFFFFFF);
    assert(!cpu_sample_resolve(0x200000000ull + 0x1000000, &index, &offset));   /* one past the end */
    assert(!cpu_sample_resolve(0x1FFFFFFFFull, &index, &offset));
    assert(cpu_sample_resolve(0x300000010ull, &index, &offset) && index == 1 && offset == 0x10);
    assert(!cpu_sample_resolve(0x400000010ull, &index, &offset));               /* dropped image */
    assert(!cpu_sample_resolve(0, &index, &offset));
}

static void unwind_checks(void) {
    uint64_t out[CPU_SAMPLE_MAX_DEPTH];
    memset(stack_memory, 0, sizeof stack_memory);
    /* A healthy chain of three records; the last has no caller. The first return
     * address carries pointer-authentication bits that must be removed. */
    stack_memory[0] = AT(4);  stack_memory[1] = 0x5A00000200004100ull;
    stack_memory[4] = AT(8);  stack_memory[5] = 0x200005000ull;
    stack_memory[8] = 0;      stack_memory[9] = 0x300000100ull;
    assert(cpu_sample_unwind(0x200004010ull, 0xdeadbeef, AT(0), LO, HI, out) == 4);
    assert(out[0] == 0x200004010ull && out[1] == 0x200004100ull &&
           out[2] == 0x200005000ull && out[3] == 0x300000100ull);

    assert(cpu_sample_unwind(0, 0, AT(0), LO, HI, out) == 0);                 /* no pc */
    assert(cpu_sample_unwind(0x200004010ull, 0, 0, LO, HI, out) == 1);        /* no frame pointer */
    assert(cpu_sample_unwind(0x200004010ull, 0, AT(1), LO, HI, out) == 1);    /* misaligned */
    assert(cpu_sample_unwind(0x200004010ull, 0, LO - 16, LO, HI, out) == 1);  /* below the stack */
    assert(cpu_sample_unwind(0x200004010ull, 0, HI - 8, LO, HI, out) == 1);   /* record straddles the top */
    assert(cpu_sample_unwind(0x200004010ull, 0, AT(0), LO, LO, out) == 1);    /* empty stack range */

    /* Next frame pointer outside the stack: the return address is kept, the walk ends. */
    stack_memory[4] = HI + 4096;
    assert(cpu_sample_unwind(0x200004010ull, 0, AT(0), LO, HI, out) == 3);
    /* A loop (the next record is the same or lower) cannot repeat forever. */
    stack_memory[4] = AT(0);
    assert(cpu_sample_unwind(0x200004010ull, 0, AT(0), LO, HI, out) == 3);
    stack_memory[0] = AT(0);
    assert(cpu_sample_unwind(0x200004010ull, 0, AT(0), LO, HI, out) == 2);
    /* A zero return address ends the walk without adding a frame. */
    stack_memory[0] = AT(4); stack_memory[1] = 0; stack_memory[4] = AT(8);
    assert(cpu_sample_unwind(0x200004010ull, 0, AT(0), LO, HI, out) == 1);

    /* Depth is capped at eight even when the chain is longer. */
    memset(stack_memory, 0, sizeof stack_memory);
    for (unsigned i = 0; i < 30; ++i) {
        stack_memory[i * 2] = AT((i + 1) * 2);
        stack_memory[i * 2 + 1] = 0x200001000ull + i;
    }
    assert(cpu_sample_unwind(0x200004010ull, 0, AT(0), LO, HI, out) == CPU_SAMPLE_MAX_DEPTH);
    assert(out[7] == 0x200001006ull);
}

static size_t drain(char *line, size_t capacity) {
    return cpu_sample_format_window(line, capacity, 1000, 5000, 500);
}

static void aggregation_and_reporting(void) {
    char line[8192];
    drain(line, sizeof line);
    assert(drain(line, sizeof line) == 0);            /* an empty window reports nothing */

    for (unsigned i = 0; i < 50; ++i) cpu_sample_note_tick();
    cpu_sample_note_suspend_error();
    cpu_sample_note_overrun();
    cpu_sample_note_overrun();
    const uint64_t hot[] = {0x200004010ull, 0x200004100ull, 0x300000100ull};
    const uint64_t other_thread_unresolved[] = {0x1c8000000ull, 0x200005008ull};
    for (unsigned i = 0; i < 30; ++i) cpu_sample_add(1, 1, hot, 3);
    for (unsigned i = 0; i < 10; ++i) cpu_sample_add(2, 0, other_thread_unresolved, 2);
    cpu_sample_add(2, 0, hot, 3);                       /* same frames, other thread: own entry */
    size_t length = cpu_sample_format_window(line, sizeof line, 5000000000ull, 5000000000ull, 500);
    assert(length && line[length - 1] == '\n');
    assert(strstr(line, "ticks=50 samples=41 unresolved_leaf=10 suspend_errors=1 overruns=2 dropped=0 stacks_total=3 omitted_stacks=0 omitted_samples=0"));
    /* Most frequent first, numeric frames only. */
    assert(strstr(line, "stacks=30:1:1:0@4010,0@4100,1@100;10:2:0:255@0,0@5008;1:2:0:0@4010,0@4100,1@100\n"));
    fputs(line, stdout);                                /* scenario for the analyzer test */

    /* The report cleared the window: nothing leaks into the next one. */
    assert(drain(line, sizeof line) == 0);
    cpu_sample_note_tick();
    cpu_sample_add(1, 1, hot, 3);
    assert(cpu_sample_format_window(line, sizeof line, 1, 1, 500));
    assert(strstr(line, "samples=1 ") && strstr(line, "stacks_total=1 ") && strstr(line, "stacks=1:1:1:"));
}

static void table_full_and_long_report_reconcile(void) {
    static char line[8192];
    for (unsigned i = 0; i < 20; ++i) cpu_sample_note_tick();   /* up to 64 samples per tick */
    unsigned added = 0;
    for (unsigned i = 0; i < CPU_SAMPLE_STACK_CAPACITY + 40; ++i) {
        uint64_t frames[CPU_SAMPLE_MAX_DEPTH];
        for (unsigned f = 0; f < CPU_SAMPLE_MAX_DEPTH; ++f) frames[f] = 0x200000000ull + 0x1000 * (f + 1) + i * 16;
        cpu_sample_add(i % 7, i % 2, frames, CPU_SAMPLE_MAX_DEPTH);
        ++added;
    }
    size_t length = cpu_sample_format_window(line, sizeof line, 9, 9, 500);
    assert(length && length < 8191);
    assert(strstr(line, "dropped=40 stacks_total=1024 "));
    assert(!strstr(line, "omitted_stacks=0 "));        /* it cannot all fit: the rest is accounted for */
    fputs(line, stdout);
    (void)added;
}

static void image_refresh_preserves_sample_ids(void) {
    CpuSampleImage a = *cpu_sample_image(0), b = *cpu_sample_image(1);
    unsigned index;
    uint64_t offset;
    char old_record[160], record[160], line[8192];
    assert(cpu_sample_format_image(old_record, sizeof old_record, 0));
    uint64_t pc = a.base + 0x10;
    cpu_sample_note_tick();
    cpu_sample_add(1, 1, &pc, 1);

    CpuSampleImage reversed[] = {b, a};
    assert(cpu_sample_set_images(reversed, 2) == 2);
    assert(cpu_sample_resolve(pc, &index, &offset) && index == 0 && offset == 0x10);
    assert(cpu_sample_resolve(b.base, &index, &offset) && index == 1);

    CpuSampleImage replacement = a;
    ++replacement.uuid[0];
    assert(cpu_sample_set_images(&replacement, 1) == 1);
    assert(cpu_sample_resolve(pc, &index, &offset) && index == 2 && offset == 0x10);
    assert(!cpu_sample_resolve(b.base, &index, &offset));
    cpu_sample_add(1, 1, &pc, 1);
    assert(drain(line, sizeof line));
    assert(strstr(line, "stacks_total=2 ") && strstr(line, "1:1:1:0@10") && strstr(line, "1:1:1:2@10"));
    assert(cpu_sample_format_image(record, sizeof record, 0) && !strcmp(record, old_record));

    CpuSampleImage variants[] = {a, a, a};
    variants[0].base += 0x800000000ull;
    variants[1].base += 0x900000000ull;
    variants[2].base += 0xa00000000ull;
    ++variants[2].text_size;
    assert(cpu_sample_set_images(variants, 3) == 3);
    assert(!cpu_sample_resolve(pc, &index, &offset));
    for (unsigned i = 0; i < 3; ++i) {
        assert(cpu_sample_resolve(variants[i].base + 0x40, &index, &offset));
        assert(index == (i == 2 ? 3u : 0u) && offset == 0x40);
    }
    assert(cpu_sample_image_count() == 4);
    assert(cpu_sample_set_images(NULL, 0) == 0 && cpu_sample_image_count() == 4);
    assert(!cpu_sample_resolve(variants[0].base, &index, &offset));

    for (unsigned i = 4; i < CPU_SAMPLE_MAX_IMAGES; ++i) {
        replacement.uuid[0] = (uint8_t)i;
        assert(cpu_sample_set_images(&replacement, 1) == 1);
        assert(cpu_sample_resolve(pc, &index, &offset) && index == i);
    }
    CpuSampleImage at_capacity[] = {replacement, b};
    at_capacity[0].uuid[0] = 0xff;
    assert(cpu_sample_set_images(at_capacity, 2) == 1);
    assert(cpu_sample_image_count() == CPU_SAMPLE_MAX_IMAGES);
    assert(!cpu_sample_resolve(pc, &index, &offset));
    assert(cpu_sample_resolve(b.base, &index, &offset) && index == 1);
}

static void gap_capture_boundaries_and_privacy(void) {
    char line[2048], exact[2048];
    const uint64_t start = 1000000000, end = start + 50000001;
    const uint64_t pcs[] = {0x200000007ull, 0xfeeddeadbeef0000ull, 0x30000009aull};
    cpu_gap_record(start - 1, 5, 1, pcs, 3);
    cpu_gap_record(start, 5, 2, pcs, 3);
    cpu_gap_record(start + 1, 0, 1, pcs, 3);
    cpu_gap_record(start + 2, 5, 0, pcs, 3);
    cpu_gap_record(start + 3, 5, 4, pcs, 3);
    cpu_gap_record(0, 5, 2, pcs, 3);
    cpu_gap_record(UINT64_MAX, 5, 2, pcs, 3);
    cpu_gap_record(end - 1, 5, 3, NULL, 200);
    cpu_gap_record(end, 5, 1, pcs, 3);
    assert(!cpu_gap_capture(0, end, 3, 4, 0));
    assert(!cpu_gap_capture(end, start, 3, 4, 0));
    assert(!cpu_gap_capture(start, UINT64_MAX, 3, 4, 0));
    assert(!cpu_gap_capture(start, start + 50000000, 3, 4, 0));
    assert(!cpu_gap_format(line, sizeof line, 1) && !line[0]);
    assert(cpu_gap_capture(start, end, 38, 49, 2) == 1);
    assert(cpu_gap_format(line, sizeof line, 1));
    assert(!strcmp(line,
        "IOS_CPU_GAP schema=1 start_ns=1000000000 end_ns=1050000001 main_thread=38 present_thread=49 "
        "sampler_thread=5 eligible=2 kept=2 dropped=2 part=1 parts=1 samples=0:2:0@7,255@0,1@9a;50000:3:255@0\n"));
    size_t length = strlen(line);
    for (size_t n = 1; n <= length; ++n) {
        memset(exact, '!', sizeof exact);
        assert(!cpu_gap_format(exact, n, 1) && exact[0] == '\0' && exact[n] == '!');
    }
    assert(cpu_gap_format(exact, length + 1, 1) == length && !strcmp(exact, line));
    assert(!cpu_gap_format(exact, sizeof exact, 0) && !exact[0]);
    assert(!cpu_gap_format(exact, sizeof exact, 2) && !exact[0]);
    assert(!cpu_gap_format(NULL, sizeof exact, 1));
    fputs(line, stdout);
    /* A clock rollover or a new ordinal starts a fresh timeline. */
    cpu_gap_record(start, 5, 1, NULL, 0);
    cpu_gap_record(start + 2000, 8, 1, pcs, 0);
    assert(cpu_gap_capture(start, end, 0, 49, 2) == 1);
    assert(cpu_gap_format(line, sizeof line, 1));
    assert(strstr(line,"sampler_thread=8 eligible=1 kept=1 dropped=2 part=1 parts=1 samples=2:1:255@0\n"));
    assert(cpu_gap_capture(1, end + 500000000, 0, 0, 3) == 1);
    assert(cpu_gap_format(line, sizeof line, 1));
    assert(strstr(line,"sampler_thread=0 eligible=0 kept=0 dropped=3 part=1 parts=1 samples=\n"));
    fputs(line, stdout);
}

static void gap_partial_part_and_unloaded_images(void) {
    const uint64_t start = 2000000000;
    const uint64_t pc = 0x200000123ull;
    for (unsigned i = 0; i < 11; ++i)
        cpu_gap_record(start + 123u + 1000u * i, 5, 1, &pc, 1);
    /* Metadata indices remain stable when a previously sampled image unloads. */
    assert(cpu_sample_set_images(NULL, 0) == 0);
    assert(cpu_gap_capture(start, start + 51000000, 3, 4, 0) == 2);
    char line[2048];
    assert(cpu_gap_format(line, sizeof line, 2));
    assert(strstr(line, "eligible=11 kept=11 dropped=0 part=2 parts=2 samples=10:1:0@123\n"));
    set_images();
}


static void gap_ring_wrap_and_parts(void) {
    const uint64_t start = 5000000000, end = start + 500000001;
    char line[2048], saved[2048];
    for (unsigned i = 0; i < 1201; ++i) {
        uint64_t pc = 0x200000000ull + i;
        cpu_gap_record(start + i * 100000u, 9, 1 + i % 3, &pc, 1);
    }
    assert(cpu_gap_capture(start, end, 19, 20, 7) == 10);
    assert(cpu_gap_format(saved, sizeof saved, 1));
    /* Snapshot ownership is independent of subsequent ring overwrites. */
    for (unsigned i = 0; i <= 1024; ++i) cpu_gap_record(end + i, 9, 1, NULL, 0);
    for (unsigned part = 1; part <= 10; ++part) {
        assert(cpu_gap_format(line, sizeof line, part));
        if (part == 1) assert(!strcmp(line,saved));
        assert(strstr(line, "sampler_thread=9 eligible=1024 kept=100 dropped=7 "));
        char suffix[256] = "";
        for (unsigned j = 0; j < 10; ++j) {
            unsigned rank = (part * 10 - 10 + j) * 1023 / 99;
            unsigned index = 177 + rank;
            size_t used = strlen(suffix);
            int n = snprintf(suffix + used, sizeof suffix - used, "%s%u:%u:0@%x", j ? ";" : "",
                             index * 100, 1 + index % 3, index);
            assert(n > 0 && (size_t)n < sizeof suffix - used);
        }
        strcat(suffix, "\n");
        assert(!strcmp(strstr(line, "samples=") + 8, suffix));
    }
    /* Only the most recent 500 ms are eligible, even for multi-second gaps.
     * dt_us is still measured from start, not from the retained window. */
    const uint64_t late = UINT64_MAX - 500000000, earliest = late - 500000000;
    const uint64_t deep[] = {0x200000001ull,0,0,0,0,0,0,0x200000008ull,0x200000009ull};
    cpu_gap_record(earliest - 1, 10, 1, deep, 9);
    cpu_gap_record(earliest, 10, 2, deep, 9);
    cpu_gap_record(late, 10, 3, deep, 9);
    assert(cpu_gap_capture(1000, late, 4, 4, 0) == 1);
    assert(cpu_gap_format(line, sizeof line, 1));
    assert(strstr(line, "eligible=1 kept=1 dropped=0 "));
    char expected[256];
    snprintf(expected, sizeof expected, "samples=%llu:2:0@1,255@0,255@0,255@0,255@0,255@0,255@0,0@8\n",
             (unsigned long long)((earliest - 1000)/1000));
    assert(strstr(line,expected));
}


int main(void) {
    set_images();
    resolve_boundaries();
    unwind_checks();
    aggregation_and_reporting();
    table_full_and_long_report_reconcile();
    char image[128];
    assert(cpu_sample_format_image(image, sizeof image, 0));
    assert(!strcmp(image, "IOS_CPU_IMAGE schema=1 index=0 uuid=4c4c446855553144a10b798185d8698a text_size=16777216\n"));
    assert(!cpu_sample_format_image(image, sizeof image, 2));
    fputs(image, stdout);
    assert(cpu_sample_format_image(image, sizeof image, 1));
    fputs(image, stdout);
    gap_capture_boundaries_and_privacy();
    gap_partial_part_and_unloaded_images();
    gap_ring_wrap_and_parts();
    image_refresh_preserves_sample_ids();
    fputs("cpu_sample_core=PASS\n", stdout);
    return 0;
}
