/* SPDX-License-Identifier: GPL-3.0-only */
#include "classic_resident.h"
#include <assert.h>
#include <string.h>

/* Invoked with the authored Counter DLL by the staged game bridge test. */
void test_classic_resident(const unsigned char *dll, size_t size) {
    SkseClassicResident *r = NULL;
    SkseTrialResult report;
    SkseX86Result trace;
    const uint64_t epoch = UINT64_C(1) << 32;
    assert(skse_classic_resident_open(dll, size, "../c.dll", epoch, 0, &r, NULL, NULL) == SKSE_RESIDENT_ARGUMENT);
    assert(skse_classic_resident_open(dll, SKSE_RESIDENT_MAX_FILE + 1, "c.dll", epoch, 0,
        &r, &report, &trace) == SKSE_RESIDENT_STARTUP);
    assert(!r && report.image_status == SKSE_PE_SIZE_LIMIT);
    assert(skse_classic_resident_open(dll, size, "c.dll", epoch, 0, &r, &report, &trace) == SKSE_RESIDENT_OK);
    assert(report.papyrus_startup_registrations == 1 && trace.status == SKSE_X86_OK);
    const SkseClassicCatalog *catalog = skse_classic_resident_catalog(r);
    assert(catalog && catalog->count == 1 && skse_classic_resident_supported(catalog->rows));
    const SkseClassicDeclaration *row = catalog->rows;
    assert(!strcmp(row->class_name, "Counter") && !strcmp(row->name, "Apply"));
    SkseClassicDeclaration form = *row;
    form.arguments[0] = SKSE_CLASSIC_CATALOG_FORM;
    assert(!skse_classic_resident_supported(&form));
    SkseClassicDeclaration candidate = *row;
    const uint32_t invalid_results[] = {1, 6, 13, SKSE_CLASSIC_CATALOG_FORM, UINT32_MAX};
    for (size_t i = 0; i < sizeof invalid_results / sizeof invalid_results[0]; ++i) {
        candidate.result = invalid_results[i];
        assert(!skse_classic_resident_supported(&candidate));
    }
    candidate.result = 0;
    assert(skse_classic_resident_supported(&candidate));
    candidate.arguments[0] = 0;
    assert(!skse_classic_resident_supported(&candidate));
    candidate.count = 0;
    assert(skse_classic_resident_supported(&candidate));
    candidate.is_static = 0;
    assert(!skse_classic_resident_supported(&candidate));
    SkseClassicScalar arg = {.type = 4, .bits = 7};
    SkseClassicScalarResult result = {.bits = 123};
    uint64_t ticket = 456;
    assert(skse_classic_resident_invoke(r, epoch, 0, &arg, 1, 0, &result, &ticket, NULL) == SKSE_RESIDENT_ARGUMENT);
    assert(ticket == 456 && result.bits == 123);
    arg.type = 3;
    assert(skse_classic_resident_invoke(r, epoch, 0, &arg, 1, 0, &result, &ticket, NULL) == SKSE_RESIDENT_OK);
    assert(ticket && result.bits == 7 && result.type == 3);
    uint64_t first = ticket;
    assert(skse_classic_resident_invoke(r, epoch, 0, &arg, 1, 0, &result, &ticket, NULL) == SKSE_RESIDENT_PENDING);
    assert(skse_classic_resident_reset(r, epoch + 1, 0) == SKSE_RESIDENT_PENDING);
    assert(skse_classic_resident_commit(r, 0, ticket) == SKSE_RESIDENT_ARGUMENT);
    skse_classic_resident_discard(r, epoch, ticket + 1);
    assert(skse_classic_resident_commit(r, epoch, ticket) == SKSE_RESIDENT_OK);
    assert(skse_classic_resident_commit(r, epoch, ticket) == SKSE_RESIDENT_ARGUMENT);
    assert(skse_classic_resident_reset(r, epoch, 0) == SKSE_RESIDENT_OK);
    assert(skse_classic_resident_invoke(r, epoch, 0, &arg, 1, 0, &result, &ticket, NULL) == SKSE_RESIDENT_OK);
    assert(ticket > first && result.bits == 14);
    assert(skse_classic_resident_commit(r, epoch, ticket) == SKSE_RESIDENT_OK);
    assert(skse_classic_resident_reset(r, epoch + 1, 0) == SKSE_RESIDENT_OK);
    assert(skse_classic_resident_catalog(r) == catalog && catalog->rows == row);
    assert(skse_classic_resident_reset(r, epoch, 0) == SKSE_RESIDENT_ARGUMENT);
    assert(skse_classic_resident_invoke(r, epoch, 0, &arg, 1, 0, &result, &ticket, NULL) == SKSE_RESIDENT_ARGUMENT);
    assert(skse_classic_resident_invoke(r, epoch + 1, 0, &arg, 1, 0, &result, &ticket, NULL) == SKSE_RESIDENT_OK);
    assert(ticket > first && result.bits == 7);
    skse_classic_resident_discard(r, epoch + 1, ticket);
    assert(!skse_classic_resident_catalog(r));
    assert(skse_classic_resident_reset(r, epoch + 2, 0) == SKSE_RESIDENT_RETIRED);
    skse_classic_resident_close(r);
}
