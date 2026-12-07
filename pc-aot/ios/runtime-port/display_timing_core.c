/* SPDX-License-Identifier: GPL-3.0-only */
#include "display_timing_core.h"
#include "performance_metrics.h"
#include <stdatomic.h>
#include <stdbool.h>

static _Atomic uint64_t last_presented_media_ns;

/* Publish an accumulated snapshot in one CAS. The fixed slots limit concurrent
 * callbacks, not buffers per frame. A token identifies a particular publication,
 * even if a preempted writer's earlier slot has since been reused. Its relaxed
 * reads of that slot are race-free; its CAS rejects the obsolete snapshot. */
enum { GPU_SLOTS = 16, SLOT_BITS = 5, PUBLISH_ATTEMPTS = 16 };
#define INCOMPLETE (UINT64_C(1) << SLOT_BITS)
#define SLOT_MASK (INCOMPLETE - 1)
static struct {
    _Atomic bool used;
    _Atomic uint64_t busy, first, last;
} gpu[GPU_SLOTS];
static _Atomic uint64_t gpu_ticket, gpu_head;

#if defined(SKYRIM_TEST_DISPLAY_INTERLEAVING)
extern void skyrim_test_display_point(unsigned point);
#define TEST_POINT(p) skyrim_test_display_point(p)
#else
#define TEST_POINT(p) ((void)0)
#endif

uint64_t skyrim_display_to_host_ns(uint64_t media_ns, uint64_t now_media_ns, uint64_t now_host_ns) {
    if (!media_ns || !now_host_ns || media_ns > now_media_ns) return 0;
    const uint64_t age = now_media_ns - media_ns;
    return age < now_host_ns ? now_host_ns - age : 0;
}

static void consume_gpu(uint64_t batch, bool report) {
    if (!batch) return;
    uint64_t busy = 0, span = 0;
    if (batch & SLOT_MASK) {
        unsigned i = (unsigned)(batch & SLOT_MASK) - 1;
        busy = atomic_load_explicit(&gpu[i].busy, memory_order_relaxed);
        span = atomic_load_explicit(&gpu[i].last, memory_order_relaxed)
             - atomic_load_explicit(&gpu[i].first, memory_order_relaxed);
        atomic_store_explicit(&gpu[i].used, false, memory_order_release);
    }
    if (report) {
        bool incomplete = (batch & INCOMPLETE) != 0;
        /* An incomplete batch contributes only failure counters, no fabricated
         * durations. Individual command-buffer timings remain available. */
        skyrim_perf_observe(SKYRIM_PERF_GPU_FRAME_BUSY, incomplete ? 0 : busy, incomplete);
        skyrim_perf_observe(SKYRIM_PERF_GPU_FRAME_SPAN, incomplete ? 0 : span, incomplete);
    }
}

static void consume_presented_gpu(uint64_t presented) {
    uint64_t head = atomic_load_explicit(&gpu_head, memory_order_acquire);
    for (unsigned attempt = 0; attempt < PUBLISH_ATTEMPTS; ++attempt) {
        /* A newer presentation may finish before this callback resumes. Its
         * batch and subsequent completions belong to that later boundary. */
        if (atomic_load_explicit(&last_presented_media_ns, memory_order_acquire) != presented) return;
        if (atomic_compare_exchange_strong_explicit(&gpu_head, &head, 0,
                memory_order_acq_rel, memory_order_acquire)) {
            consume_gpu(head, true);
            return;
        }
    }
    if (atomic_load_explicit(&last_presented_media_ns, memory_order_acquire) == presented)
        atomic_fetch_or_explicit(&gpu_head, INCOMPLETE, memory_order_release);
}

void skyrim_display_reset(void) {
    atomic_store_explicit(&last_presented_media_ns, 0, memory_order_relaxed);
    consume_gpu(atomic_exchange_explicit(&gpu_head, 0, memory_order_acquire), false);
}

void skyrim_display_gpu_completed(uint64_t start, uint64_t end, int ok, uint64_t end_host_ns) {
    if (!ok || !start || end < start) {
        skyrim_perf_observe(SKYRIM_PERF_GPU_COMMAND_BUFFER, 0, 1);
        return;
    }
    const uint64_t duration = end - start;
    if (end_host_ns > duration)
        skyrim_perf_observe_span(SKYRIM_PERF_GPU_COMMAND_BUFFER, end_host_ns - duration, end_host_ns);
    else
        skyrim_perf_observe(SKYRIM_PERF_GPU_COMMAND_BUFFER, duration, 0);

    uint64_t ticket = atomic_fetch_add_explicit(&gpu_ticket, 1, memory_order_relaxed);
    for (unsigned n = 0; n < GPU_SLOTS; ++n) {
        unsigned i = (unsigned)(ticket + n) % GPU_SLOTS;
        if (atomic_load_explicit(&gpu[i].used, memory_order_relaxed)) continue;
        bool was_used = false;
        if (!atomic_compare_exchange_strong_explicit(&gpu[i].used, &was_used, true,
                memory_order_acquire, memory_order_relaxed)) continue;
        TEST_POINT(1);
        uint64_t head = atomic_load_explicit(&gpu_head, memory_order_acquire);
        for (unsigned attempt = 0; attempt < PUBLISH_ATTEMPTS; ++attempt) {
            uint64_t first = start, last = end, busy = duration;
            uint64_t next = (ticket << (SLOT_BITS + 1)) | (i + 1) | (head & INCOMPLETE);
            unsigned old_slot = (unsigned)(head & SLOT_MASK);
            if (old_slot) {
                uint64_t prior_first = atomic_load_explicit(&gpu[old_slot - 1].first, memory_order_relaxed);
                uint64_t prior_last = atomic_load_explicit(&gpu[old_slot - 1].last, memory_order_relaxed);
                uint64_t total = atomic_load_explicit(&gpu[old_slot - 1].busy, memory_order_relaxed);
                if (prior_first < first) first = prior_first;
                if (prior_last > last) last = prior_last;
                if (UINT64_MAX - busy < total) next |= INCOMPLETE;
                else busy += total;
            }
            atomic_store_explicit(&gpu[i].first, first, memory_order_relaxed);
            atomic_store_explicit(&gpu[i].last, last, memory_order_relaxed);
            atomic_store_explicit(&gpu[i].busy, busy, memory_order_relaxed);
            TEST_POINT(3);
            if (atomic_compare_exchange_strong_explicit(&gpu_head, &head, next,
                    memory_order_acq_rel, memory_order_acquire)) {
                if (old_slot) atomic_store_explicit(&gpu[old_slot - 1].used, false, memory_order_release);
                return;
            }
        }
        atomic_store_explicit(&gpu[i].used, false, memory_order_release);
        break;
    }
    atomic_fetch_or_explicit(&gpu_head, INCOMPLETE, memory_order_release);
}

void skyrim_display_presented(uint64_t presented, uint64_t acquired,
                              uint64_t now_media, uint64_t now_host) {
    if (!presented) {
        skyrim_perf_observe(SKYRIM_PERF_DISPLAY_DROPPED, 0, 0);
        return;
    }
    if (acquired && presented >= acquired)
        skyrim_perf_observe(SKYRIM_PERF_DISPLAY_LATENCY, presented - acquired, 0);

    uint64_t previous = atomic_load_explicit(&last_presented_media_ns, memory_order_relaxed);
    TEST_POINT(2);
    do {
        if (presented <= previous) return;
    } while (!atomic_compare_exchange_strong_explicit(&last_presented_media_ns, &previous, presented,
                 memory_order_relaxed, memory_order_relaxed));

    TEST_POINT(4);
    consume_presented_gpu(presented);
    if (previous) {
        const uint64_t host_end = skyrim_display_to_host_ns(presented, now_media, now_host);
        const uint64_t host_start = skyrim_display_to_host_ns(previous, now_media, now_host);
        if (host_start && host_end > host_start)
            skyrim_perf_observe_span(SKYRIM_PERF_DISPLAY_INTERVAL, host_start, host_end);
        else
            skyrim_perf_observe(SKYRIM_PERF_DISPLAY_INTERVAL, presented - previous, 0);
    }
}
