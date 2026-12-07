/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opt-in CPU sampling for performance analysis; off unless SKYRIM_IOS_CPU_SAMPLE=1
 * (the startup "CPU sampling" switch sets it). Starts one dedicated thread that,
 * about every 2 ms by default (SKYRIM_IOS_CPU_SAMPLE_HZ=50..1000), briefly stops
 * each running thread of this process, reads its program counter and frame
 * chain, and resumes it. It also observes the main thread while it waits so
 * a long frame can be correlated with that wait. The aggregate CPU profile
 * still counts only running threads. It writes numeric image-relative data:
 * an anonymous thread ordinal and offsets inside this app's own images, never
 * names or paths. Prints one IOS_CPU_SAMPLER line stating whether it started.
 * Call once on the main thread. Returns 1 when sampling started. */
int skyrim_cpu_sampler_start(void);
/* Called after a long inter-present interval. Queues its endpoints without
 * waiting for the sampler or formatting output on the rendering thread. */
void skyrim_cpu_sampler_frame_gap(uint64_t start_ns, uint64_t end_ns);

#ifdef __cplusplus
}
#endif
