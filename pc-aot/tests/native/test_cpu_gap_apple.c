/* SPDX-License-Identifier: GPL-3.0-only */
/* Real pthreads and clock; the Mach sampler and the anonymous ordinal provider
 * are linked from the app. The Python test correlates these intervals after exit. */
#define _POSIX_C_SOURCE 200809L
#include "cpu_sampler.h"
#include "performance_metrics.h"
#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static void sleep_ms(unsigned ms) {
    struct timespec rest = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000};
    while (nanosleep(&rest, &rest) == -1) assert(errno == EINTR);
}

static void *claim_first_ordinal(void *ignored) {
    (void)ignored;
    assert(skyrim_perf_thread_ordinal() != 0); /* Force the two ordinal domains to start differently. */
    return NULL;
}

static void present_intervals(const char *role) {
    const uint64_t ordinal = skyrim_perf_thread_ordinal();
    assert(ordinal);
    for (unsigned i = 0; i < 3; ++i) {
        uint64_t start = skyrim_perf_now_ns();
        sleep_ms(220);
        uint64_t end = skyrim_perf_now_ns();
        assert(end - start > UINT64_C(50000000));
        /* A strictly 50 ms interval inside the observed 220 ms wait. Its
         * endpoints differ from the eligible interval and must never appear. */
        skyrim_cpu_sampler_frame_gap(start, start + UINT64_C(50000000));
        skyrim_cpu_sampler_frame_gap(start, end);
        printf("EXPECT %s %" PRIu64 " %" PRIu64 " %" PRIu64 "\n", role, start, end, ordinal);
    }
}

static void *present_on_worker(void *ignored) {
    (void)ignored;
    present_intervals("worker");
    return NULL;
}

/* Provide a known app frame to the regular running-only aggregate. Most of
 * the interval is spent inside this function rather than a clock call. */
__attribute__((noinline)) static void run_on_main(void) {
    uint64_t start = skyrim_perf_now_ns();
    volatile uint32_t value = 1;
    do {
        for (unsigned j = 0; j < 50000; ++j) value = value * 33u + j;
    } while (skyrim_perf_now_ns() - start < UINT64_C(400000000));
}

int main(int argc, char **argv) {
    assert(argc == 2);
    pthread_t thread;
    assert(pthread_create(&thread, NULL, claim_first_ordinal, NULL) == 0);
    assert(pthread_join(thread, NULL) == 0);
    uint64_t main_ordinal = skyrim_perf_thread_ordinal();
    assert(main_ordinal > 1);
    printf("MAIN %" PRIu64 "\n", main_ordinal);
    int enabled = strcmp(argv[1], "on") == 0;
    assert(skyrim_cpu_sampler_start() == enabled);
    if (!enabled) {
        uint64_t start = skyrim_perf_now_ns();
        sleep_ms(150);
        skyrim_cpu_sampler_frame_gap(start, skyrim_perf_now_ns());
        sleep_ms(150);
        return 0;
    }
    sleep_ms(150);
    run_on_main();
    assert(pthread_create(&thread, NULL, present_on_worker, NULL) == 0);
    assert(pthread_join(thread, NULL) == 0);  /* The main thread waits throughout the worker's events. */
    present_intervals("main");
    /* Wait for the actual five-second running-only aggregate, needed to
     * identify the sampler ordinal independently of the long-gap records. */
    sleep_ms(5000);
    return 0;
}
