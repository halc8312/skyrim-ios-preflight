/* SPDX-License-Identifier: GPL-3.0-only */
#include "cpu_sample_core.h"
#include <stdio.h>
#include <string.h>

/* Everything below runs on the sampler thread only. */
static CpuSampleImage images[CPU_SAMPLE_MAX_IMAGES];
static unsigned image_count;
static struct {
    uint64_t base;
    uint32_t text_size;
    unsigned index;
} loaded_images[CPU_SAMPLE_MAX_IMAGES];
static unsigned loaded_count;

typedef struct Stack {
    uint64_t hash;
    uint32_t count;
    uint32_t offset[CPU_SAMPLE_MAX_DEPTH];
    uint16_t thread;
    uint8_t main_thread, depth, used;
    uint8_t image[CPU_SAMPLE_MAX_DEPTH];
} Stack;
static Stack stacks[CPU_SAMPLE_STACK_CAPACITY];
static unsigned stacks_used;
static struct { unsigned ticks, samples, unresolved_leaf, suspend_errors, overruns, dropped; } window;

unsigned cpu_sample_set_images(const CpuSampleImage *list, unsigned count) {
    loaded_count = 0;
    for (unsigned i = 0; list && i < count && loaded_count < CPU_SAMPLE_MAX_IMAGES; ++i) {
        /* A text size above 32 bits cannot be stored in an offset; drop it
         * rather than report wrapped offsets. */
        if (!list[i].base || !list[i].text_size || list[i].text_size > UINT32_MAX) continue;
        unsigned index = 0;
        while (index < image_count && (images[index].text_size != list[i].text_size ||
               memcmp(images[index].uuid, list[i].uuid, sizeof list[i].uuid))) ++index;
        if (index == image_count) {
            if (image_count == CPU_SAMPLE_MAX_IMAGES) continue;
            images[image_count++] = list[i];
        }
        loaded_images[loaded_count].base = list[i].base;
        loaded_images[loaded_count].text_size = (uint32_t)list[i].text_size;
        loaded_images[loaded_count].index = index;
        ++loaded_count;
    }
    return loaded_count;
}
unsigned cpu_sample_image_count(void) { return image_count; }
const CpuSampleImage *cpu_sample_image(unsigned index) { return index < image_count ? &images[index] : NULL; }

int cpu_sample_resolve(uint64_t pc, unsigned *index, uint64_t *offset) {
    for (unsigned i = 0; i < loaded_count; ++i) {
        if (pc >= loaded_images[i].base && pc - loaded_images[i].base < loaded_images[i].text_size) {
            *index = loaded_images[i].index;
            *offset = pc - loaded_images[i].base;
            return 1;
        }
    }
    return 0;
}

/* Arm64 user addresses on iOS fit well inside 40 bits; pointer-authentication
 * signatures live above them. Anything that still fails to resolve is counted
 * as unresolved, never guessed. */
static uint64_t strip(uint64_t value) { return value & UINT64_C(0x000000FFFFFFFFFF); }

unsigned cpu_sample_unwind(uint64_t pc, uint64_t lr, uint64_t fp,
                           uint64_t stack_lo, uint64_t stack_hi,
                           uint64_t out[CPU_SAMPLE_MAX_DEPTH]) {
    (void)lr; /* After a call returns lr names this function itself, not its caller. */
    unsigned depth = 0;
    pc = strip(pc);
    if (!pc) return 0;
    out[depth++] = pc;
    uint64_t previous = 0;
    while (depth < CPU_SAMPLE_MAX_DEPTH) {
        /* One 16-byte frame record: [fp] = caller's fp, [fp + 8] = return address. */
        if (fp & 15u || fp < stack_lo || stack_hi < 16 || fp > stack_hi - 16 || fp <= previous) break;
        const uint64_t *record = (const uint64_t *)(uintptr_t)fp;
        const uint64_t next_fp = record[0];
        const uint64_t ret = strip(record[1]);
        if (!ret) break;
        out[depth++] = ret;
        previous = fp;
        if (next_fp <= fp) break;     /* the chain must move up the stack */
        fp = next_fp;
    }
    return depth;
}

static uint64_t fnv(uint64_t h, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) {
        h ^= (value >> (i * 8)) & 0xffu;
        h *= UINT64_C(1099511628211);
    }
    return h;
}

void cpu_sample_note_tick(void) { ++window.ticks; }
void cpu_sample_note_suspend_error(void) { ++window.suspend_errors; }
void cpu_sample_note_overrun(void) { ++window.overruns; }

void cpu_sample_add(unsigned thread_ordinal, int is_main, const uint64_t *frames, unsigned depth) {
    if (!frames || !depth) return;
    if (depth > CPU_SAMPLE_MAX_DEPTH) depth = CPU_SAMPLE_MAX_DEPTH;
    Stack key;
    memset(&key, 0, sizeof key);
    key.thread = thread_ordinal > UINT16_MAX ? UINT16_MAX : (uint16_t)thread_ordinal;
    key.main_thread = is_main ? 1 : 0;
    key.depth = (uint8_t)depth;
    uint64_t hash = fnv(fnv(UINT64_C(14695981039346656037), key.thread), key.main_thread * 256u + depth);
    for (unsigned i = 0; i < depth; ++i) {
        unsigned image;
        uint64_t offset;
        if (cpu_sample_resolve(frames[i], &image, &offset)) {
            key.image[i] = (uint8_t)image;
            key.offset[i] = (uint32_t)offset;
        } else {
            key.image[i] = CPU_SAMPLE_UNRESOLVED;
        }
        hash = fnv(hash, ((uint64_t)key.image[i] << 32) | key.offset[i]);
    }
    ++window.samples;
    if (key.image[0] == CPU_SAMPLE_UNRESOLVED) ++window.unresolved_leaf;
    key.hash = hash;
    for (unsigned probe = 0; probe < CPU_SAMPLE_STACK_CAPACITY; ++probe) {
        Stack *slot = &stacks[(hash + probe) & (CPU_SAMPLE_STACK_CAPACITY - 1)];
        if (!slot->used) {
            *slot = key;
            slot->used = 1;
            slot->count = 1;
            ++stacks_used;
            return;
        }
        if (slot->hash == hash && slot->thread == key.thread && slot->main_thread == key.main_thread &&
            slot->depth == key.depth && !memcmp(slot->image, key.image, sizeof key.image) &&
            !memcmp(slot->offset, key.offset, sizeof key.offset)) {
            ++slot->count;
            return;
        }
    }
    ++window.dropped;   /* table full: counted, never silently lost */
}

size_t cpu_sample_format_window(char *out, size_t capacity, uint64_t end_ns,
                                uint64_t window_ns, unsigned target_hz) {
    if (!out || capacity < 512) return 0;
    if (!window.ticks) return 0;
    /* Reserve the header; stacks are appended most frequent first until full. */
    const unsigned total_stacks = stacks_used;
    unsigned listed = 0, omitted_stacks = 0;
    uint64_t omitted_samples = 0;
    char body[7000];
    size_t used = 0;
    body[0] = 0;
    for (;;) {
        Stack *best = NULL;
        for (unsigned i = 0; i < CPU_SAMPLE_STACK_CAPACITY; ++i)
            if (stacks[i].used && (!best || stacks[i].count > best->count)) best = &stacks[i];
        if (!best) break;
        char piece[256];
        int n = snprintf(piece, sizeof piece, "%s%u:%u:%u:", listed ? ";" : "",
                         best->count, best->thread, best->main_thread);
        for (unsigned f = 0; f < best->depth && n > 0 && (size_t)n < sizeof piece; ++f) {
            int m = snprintf(piece + n, sizeof piece - (size_t)n, "%s%u@%x", f ? "," : "",
                             best->image[f], best->offset[f]);
            if (m < 0 || (size_t)m >= sizeof piece - (size_t)n) { n = -1; break; }
            n += m;
        }
        if (n > 0 && used + (size_t)n < sizeof body) {
            memcpy(body + used, piece, (size_t)n);
            used += (size_t)n;
            body[used] = 0;
            ++listed;
        } else {
            /* No room: this and every remaining stack is accounted for, not listed. */
            for (unsigned i = 0; i < CPU_SAMPLE_STACK_CAPACITY; ++i) {
                if (!stacks[i].used) continue;
                ++omitted_stacks;
                omitted_samples += stacks[i].count;
            }
            break;
        }
        best->used = 0;     /* consumed; the rest of the table is cleared below */
        best->count = 0;
    }
    int length = snprintf(out, capacity,
        "IOS_CPU_SAMPLE schema=1 end_ns=%llu window_ns=%llu target_hz=%u ticks=%u samples=%u "
        "unresolved_leaf=%u suspend_errors=%u overruns=%u dropped=%u stacks_total=%u "
        "omitted_stacks=%u omitted_samples=%llu stacks=%s\n",
        (unsigned long long)end_ns, (unsigned long long)window_ns, target_hz, window.ticks,
        window.samples, window.unresolved_leaf, window.suspend_errors, window.overruns,
        window.dropped, total_stacks, omitted_stacks, (unsigned long long)omitted_samples, body);
    memset(stacks, 0, sizeof stacks);
    stacks_used = 0;
    memset(&window, 0, sizeof window);
    if (length < 0 || (size_t)length >= capacity) return 0;
    return (size_t)length;
}

size_t cpu_sample_format_image(char *out, size_t capacity, unsigned index) {
    if (!out || index >= image_count) return 0;
    char uuid[33];
    for (unsigned i = 0; i < 16; ++i) snprintf(uuid + i * 2, 3, "%02x", images[index].uuid[i]);
    int n = snprintf(out, capacity, "IOS_CPU_IMAGE schema=1 index=%u uuid=%s text_size=%llu\n",
                     index, uuid, (unsigned long long)images[index].text_size);
    return n > 0 && (size_t)n < capacity ? (size_t)n : 0;
}

/* All ring and snapshot operations are confined to the sampler thread. Samples
 * hold resolved frame identities from the time of observation; later ASLR or
 * image-table refreshes must not reinterpret them. */
enum { GAP_RING = 1024, GAP_KEEP = 100, GAP_PER_PART = 10 };
#define GAP_THRESHOLD_NS UINT64_C(50000000)
#define GAP_HISTORY_NS UINT64_C(500000000)

typedef struct GapSample {
    uint64_t at_ns;
    uint32_t offsets[CPU_SAMPLE_MAX_DEPTH];
    uint8_t images[CPU_SAMPLE_MAX_DEPTH];
    uint8_t depth, state;
} GapSample;
static struct {
    GapSample samples[GAP_RING];
    unsigned oldest, count, ordinal;
    uint64_t last_ns;
} gap_ring;
static struct {
    GapSample samples[GAP_KEEP];
    uint64_t start_ns, end_ns, main_thread, present_thread;
    unsigned ordinal, eligible, kept, dropped, parts;
} gap_report;

void cpu_gap_record(uint64_t at_ns, unsigned ordinal, unsigned state, const uint64_t *pcs, unsigned depth) {
    if (!at_ns || at_ns == UINT64_MAX || !ordinal || state < 1 || state > 3) return;
    if (at_ns < gap_ring.last_ns || ordinal != gap_ring.ordinal) {
        gap_ring.oldest = gap_ring.count = 0;
    }
    gap_ring.last_ns = at_ns;
    gap_ring.ordinal = ordinal;
    unsigned slot = (gap_ring.oldest + gap_ring.count) % GAP_RING;
    if (gap_ring.count == GAP_RING) gap_ring.oldest = (gap_ring.oldest + 1) % GAP_RING;
    else ++gap_ring.count;
    GapSample *observation = &gap_ring.samples[slot];
    observation->at_ns = at_ns;
    observation->state = (uint8_t)state;
    if (depth > CPU_SAMPLE_MAX_DEPTH) depth = CPU_SAMPLE_MAX_DEPTH;
    observation->depth = pcs && depth ? (uint8_t)depth : 1;
    for (unsigned i = 0; i < observation->depth; ++i) {
        unsigned image;
        uint64_t offset;
        if (pcs && depth && cpu_sample_resolve(pcs[i], &image, &offset)) {
            observation->images[i] = (uint8_t)image;
            observation->offsets[i] = (uint32_t)offset;
        } else {
            observation->images[i] = CPU_SAMPLE_UNRESOLVED;
            observation->offsets[i] = 0;
        }
    }
}

unsigned cpu_gap_capture(uint64_t start_ns, uint64_t end_ns, uint64_t main_thread,
                         uint64_t present_thread, unsigned dropped) {
    gap_report.parts = 0;
    if (!start_ns || end_ns == UINT64_MAX || end_ns <= start_ns || end_ns - start_ns <= GAP_THRESHOLD_NS)
        return 0;

    const uint64_t oldest_ns = end_ns - start_ns > GAP_HISTORY_NS ? end_ns - GAP_HISTORY_NS : start_ns;
    unsigned first = 0, eligible = 0;
    for (unsigned i = 0; i < gap_ring.count; ++i) {
        uint64_t at = gap_ring.samples[(gap_ring.oldest + i) % GAP_RING].at_ns;
        if (at >= end_ns) break;
        if (at < oldest_ns) continue;
        if (!eligible) first = i;
        ++eligible;
    }
    const unsigned kept = eligible < GAP_KEEP ? eligible : GAP_KEEP;
    for (unsigned i = 0; i < kept; ++i) {
        /* Sample even ranks among observations, preserving both endpoints.
         * This leaves genuine gaps in the timeline visible. */
        unsigned rank = kept == eligible ? i : i * (eligible - 1) / (kept - 1);
        gap_report.samples[i] = gap_ring.samples[(gap_ring.oldest + first + rank) % GAP_RING];
    }
    gap_report.start_ns = start_ns;
    gap_report.end_ns = end_ns;
    gap_report.main_thread = main_thread;
    gap_report.present_thread = present_thread;
    gap_report.ordinal = kept ? gap_ring.ordinal : 0;
    gap_report.eligible = eligible;
    gap_report.kept = kept;
    gap_report.dropped = dropped;
    gap_report.parts = kept ? (kept + GAP_PER_PART - 1) / GAP_PER_PART : 1;
    return gap_report.parts;
}

size_t cpu_gap_format(char *out, size_t capacity, unsigned one_based_part) {
    if (!out || !capacity) return 0;
    out[0] = '\0';
    if (!one_based_part || one_based_part > gap_report.parts) return 0;
    int n = snprintf(out, capacity,
        "IOS_CPU_GAP schema=1 start_ns=%llu end_ns=%llu main_thread=%llu present_thread=%llu "
        "sampler_thread=%u eligible=%u kept=%u dropped=%u part=%u parts=%u samples=",
        (unsigned long long)gap_report.start_ns, (unsigned long long)gap_report.end_ns,
        (unsigned long long)gap_report.main_thread, (unsigned long long)gap_report.present_thread,
        gap_report.ordinal, gap_report.eligible, gap_report.kept, gap_report.dropped,
        one_based_part, gap_report.parts);
    if (n < 0 || (size_t)n >= capacity) goto insufficient;
    size_t used = (size_t)n;
    unsigned first = (one_based_part - 1) * GAP_PER_PART;
    for (unsigned i = first; i < gap_report.kept && i < first + GAP_PER_PART; ++i) {
        const GapSample *sample = &gap_report.samples[i];
        uint64_t dt_us = (sample->at_ns - gap_report.start_ns) / 1000;
        n = snprintf(out + used, capacity - used, "%s%llu:%u:", i == first ? "" : ";",
                     (unsigned long long)dt_us, (unsigned)sample->state);
        if (n < 0 || (size_t)n >= capacity - used) goto insufficient;
        used += (size_t)n;
        for (unsigned j = 0; j < sample->depth; ++j) {
            n = snprintf(out + used, capacity - used, "%s%u@%x", j ? "," : "",
                         (unsigned)sample->images[j], (unsigned)sample->offsets[j]);
            if (n < 0 || (size_t)n >= capacity - used) goto insufficient;
            used += (size_t)n;
        }
    }
    if (capacity - used < 2) goto insufficient;
    out[used++] = '\n';
    out[used] = '\0';
    return used;
insufficient:
    out[0] = '\0';
    return 0;
}
