/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef SKYRIM_CLASSIC_RESIDENT_H
#define SKYRIM_CLASSIC_RESIDENT_H
#include "classic_scalar.h"
#include "plugin_trial.h"

typedef struct SkseClassicResident SkseClassicResident;
typedef enum {
    SKSE_RESIDENT_OK, SKSE_RESIDENT_ARGUMENT, SKSE_RESIDENT_MEMORY,
    SKSE_RESIDENT_STARTUP, SKSE_RESIDENT_REGISTRATION, SKSE_RESIDENT_SIGNATURE,
    SKSE_RESIDENT_RETIRED, SKSE_RESIDENT_EXECUTION, SKSE_RESIDENT_RESULT,
    SKSE_RESIDENT_PENDING
} SkseResidentStatus;
enum {
    SKSE_RESIDENT_MAX_FILE = 8 * 1024 * 1024,
    SKSE_RESIDENT_MAX_IMAGE = 8 * 1024 * 1024,
    SKSE_RESIDENT_CALL_WORK = 100000
};

/* One serialized owner. Inputs are borrowed for open only. The optional
 * reports describe initialization and the registration callback respectively.
 * No guest-accessible files, host views, hook sites or save providers. */
SkseResidentStatus skse_classic_resident_open(const uint8_t *dll, size_t size, const char *basename,
    uint64_t epoch, uint32_t uptime_ms, SkseClassicResident **out, SkseTrialResult *, SkseX86Result *);
void skse_classic_resident_close(SkseClassicResident *);
/* Use a strictly newer epoch on world replacement. Same epoch is a no-op.
 * A used image is recreated from retained bytes and its catalog compared.
 * A failed recreation retires it. Row addresses survive successful resets. */
SkseResidentStatus skse_classic_resident_reset(SkseClassicResident *, uint64_t epoch, uint32_t uptime_ms);

/* Borrowed immutable rows in registration order. The host must check PEX
 * signatures and reject collisions across providers before exposing rows. */
const SkseClassicCatalog *skse_classic_resident_catalog(const SkseClassicResident *);
bool skse_classic_resident_supported(const SkseClassicDeclaration *);
const char *skse_classic_resident_status_name(SkseResidentStatus);
unsigned skse_classic_resident_deferred(const SkseClassicResident *);
/* Identify a stop-only service from any failed phase. Returned names are static. */
bool skse_classic_resident_stop(uint32_t token, const char **library, const char **symbol);

/* One outstanding result, published by the host only to its original live
 * receiver. Failure leaves output and ticket unchanged. Execution faults and
 * discard retire the entire private image since its state may have changed. */
SkseResidentStatus skse_classic_resident_invoke(SkseClassicResident *, uint64_t epoch, size_t row,
    const SkseClassicScalar *, size_t count, uint32_t uptime_ms, SkseClassicScalarResult *,
    uint64_t *ticket, SkseX86Result *);
SkseResidentStatus skse_classic_resident_commit(SkseClassicResident *, uint64_t epoch, uint64_t ticket);
void skse_classic_resident_discard(SkseClassicResident *, uint64_t epoch, uint64_t ticket);
#endif
