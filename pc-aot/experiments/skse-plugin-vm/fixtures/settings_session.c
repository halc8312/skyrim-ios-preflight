/* SPDX-License-Identifier: GPL-3.0-only */
#include "classic_settings.h"
#include "owned_storage.h"
#include "mod_papyrus_inputs.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef SKYRIM_TEST_CLASSIC_VALUES_ENGINE
#include "classic_values_engine.h"
#endif

static const char profile_path[] = "../WearableLanternsData/profile1";
static const char title[] = "ランタンの明かり";

static uint8_t *read_file(const char *path, size_t *size) {
    FILE *file = fopen(path, "rb");
    assert(file && fseek(file, 0, SEEK_END) == 0);
    long end = ftell(file);
    assert(end > 0 && end <= 1024 * 1024 && fseek(file, 0, SEEK_SET) == 0);
    uint8_t *bytes = malloc((size_t)end);
    assert(bytes && fread(bytes, 1, (size_t)end, file) == (size_t)end && fclose(file) == 0);
    *size = (size_t)end;
    return bytes;
}

static SkseClassicScalar string(const char *value) {
    return (SkseClassicScalar){.type = 2, .text = value, .text_size = strlen(value) + 1};
}

static SkseClassicScalar scalar(uint32_t type, uint32_t bits) {
    return (SkseClassicScalar){.type = type, .bits = bits};
}

static SkseClassicSettings *open_settings(const SkseSettingsInputs *inputs) {
    SkseClassicSettings *settings = NULL;
    SkseSettingsStatus status = skse_classic_settings_open(inputs, &settings);
    if (status) fprintf(stderr, "open failed: %u\n", status);
    assert(status == SKSE_SETTINGS_OK && settings);
    return settings;
}

static SkseClassicScalarResult invoke(SkseClassicSettings *settings, uint64_t epoch, SkseSettingsMethod method,
                                     const SkseClassicScalar *arguments, size_t count, uint64_t *ticket) {
    SkseClassicScalarResult result;
    SkseX86Result trace;
    SkseSettingsStatus status = skse_classic_settings_invoke(settings, epoch, method, arguments, count, 4510,
        &result, ticket, &trace);
    if (status) fprintf(stderr, "method=%u status=%u vm=%u ip=%08x address=%08x work=%u\n",
                        method, status, trace.status, trace.instruction_va, trace.fault_address, trace.work);
    assert(status == SKSE_SETTINGS_OK && trace.work && *ticket);
    return result;
}

static SkseClassicScalarResult call(SkseClassicSettings *settings, uint64_t epoch, SkseSettingsMethod method,
                                   const SkseClassicScalar *arguments, size_t count) {
    uint64_t ticket;
    SkseClassicScalarResult result = invoke(settings, epoch, method, arguments, count, &ticket);
    assert(skse_classic_settings_commit(settings, epoch, ticket) == SKSE_SETTINGS_OK);
    assert(skse_classic_settings_commit(settings, epoch, ticket) == SKSE_SETTINGS_ARGUMENT);
    return result;
}

static uint32_t reopen_brightness(const SkseSettingsInputs *inputs) {
    SkseClassicSettings *reader = open_settings(inputs);
    const SkseClassicScalar args[] = {string(profile_path), string("brightness"), scalar(3, UINT32_MAX)};
    SkseClassicScalarResult value;
    assert(skse_classic_settings_prepare(reader, inputs->epoch, args, 4350, &value, NULL) == SKSE_SETTINGS_OK);
    skse_classic_settings_close(reader);
    assert(value.type == 3);
    return value.bits;
}

static void check_standard_settings(SkseSettingsInputs inputs) {
    const uint64_t epoch = inputs.epoch;
    SkseClassicSettings *settings = open_settings(&inputs);
    const char *invalid[] = {"", ".json", "/a", "a/", "a//b", "a/../b", "../Other/file", "C:/x",
                             "a\\b", "a.json.json", "a/b/c/d", "../WearableLanternsData/a/b"};
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        SkseClassicScalar args[] = {string(invalid[i]), scalar(5, 0)};
        SkseClassicScalarResult out = {.bits = 33};
        uint64_t ticket = 55;
        assert(skse_classic_settings_invoke(settings, epoch, SKSE_SETTINGS_SAVE, args, 2, 0, &out, &ticket,
            NULL) == SKSE_SETTINGS_ARGUMENT && ticket == 55 && out.bits == 33);
    }
    SkseClassicScalar args[] = {string("profile1"), string("brightness"), scalar(3, 64)};
    assert(call(settings, epoch, SKSE_SETTINGS_HAS_INT, args, 2).bits == 0);
    assert(call(settings, epoch, SKSE_SETTINGS_SET_INT, args, 3).bits == 64);
    assert(call(settings, epoch, SKSE_SETTINGS_HAS_INT, args, 2).bits == 1);
    assert(call(settings, epoch, SKSE_SETTINGS_HAS_FLOAT, args, 2).bits == 0);
    assert(call(settings, epoch, SKSE_SETTINGS_HAS_STRING, args, 2).bits == 0);
    SkseClassicScalar save[] = {args[0], scalar(5, 0)};
    assert(call(settings, epoch, SKSE_SETTINGS_SAVE, save, 2).bits == 1);
    save[0] = args[0] = string("Sample/Config/values.json");
    args[2] = scalar(4, 0x3fc00000);
    assert(call(settings, epoch, SKSE_SETTINGS_SET_FLOAT, args, 3).bits == args[2].bits);
    assert(call(settings, epoch, SKSE_SETTINGS_HAS_FLOAT, args, 2).bits == 1);
    args[1] = string("name");
    args[2] = string(title);
    assert(!strcmp(call(settings, epoch, SKSE_SETTINGS_SET_STRING, args, 3).text, title));
    assert(call(settings, epoch, SKSE_SETTINGS_HAS_STRING, args, 2).bits == 1);
    assert(call(settings, epoch, SKSE_SETTINGS_SAVE, save, 2).bits == 1);
    skse_classic_settings_close(settings);

    settings = open_settings(&inputs);
    args[0] = string("sample/config/values");
    args[2] = string("missing");
    assert(!strcmp(call(settings, epoch, SKSE_SETTINGS_GET_STRING, args, 3).text, title));
    /* Reset one typed value while retaining other types under the same key. */
    args[1] = string("brightness");
    args[2] = scalar(3, 12);
    assert(call(settings, epoch, SKSE_SETTINGS_SET_INT, args, 3).bits == 12);
    args[2] = string("reset me");
    assert(!strcmp(call(settings, epoch, SKSE_SETTINGS_SET_STRING, args, 3).text, "reset me"));
    assert(call(settings, epoch, SKSE_SETTINGS_UNSET_INT, args, 2).bits == 1);
    assert(call(settings, epoch, SKSE_SETTINGS_UNSET_INT, args, 2).bits == 0);
    assert(call(settings, epoch, SKSE_SETTINGS_HAS_FLOAT, args, 2).bits == 1);
    assert(call(settings, epoch, SKSE_SETTINGS_HAS_STRING, args, 2).bits == 1);
    assert(call(settings, epoch, SKSE_SETTINGS_UNSET_STRING, args, 2).bits == 1);
    args[1] = string("temporary");
    args[2] = scalar(4, 0x3f800000);
    assert(call(settings, epoch, SKSE_SETTINGS_SET_FLOAT, args, 3).bits == args[2].bits);
    assert(call(settings, epoch, SKSE_SETTINGS_UNSET_FLOAT, args, 2).bits == 1);
    save[0] = args[0];
    assert(call(settings, epoch, SKSE_SETTINGS_SAVE, save, 2).bits == 1);
    skse_classic_settings_close(settings);
    settings = open_settings(&inputs);
    assert(call(settings, epoch, SKSE_SETTINGS_HAS_FLOAT, args, 2).bits == 0);
    args[1] = string("brightness");
    assert(call(settings, epoch, SKSE_SETTINGS_HAS_INT, args, 2).bits == 0);
    assert(call(settings, epoch, SKSE_SETTINGS_HAS_STRING, args, 2).bits == 0);
    assert(call(settings, epoch, SKSE_SETTINGS_HAS_FLOAT, args, 2).bits == 1);
    args[0] = string("profile1.json");
    args[1] = string("brightness");
    args[2] = scalar(3, 99);
    assert(call(settings, epoch, SKSE_SETTINGS_GET_INT, args, 3).bits == 64);
    args[0] = string(profile_path);
    assert(call(settings, epoch, SKSE_SETTINGS_GET_INT, args, 3).bits == 39);
    skse_classic_settings_close(settings);

    ++inputs.profile[0];
    settings = open_settings(&inputs);
    args[0] = string("profile1");
    assert(call(settings, epoch, SKSE_SETTINGS_GET_INT, args, 3).bits == 99);
    assert(call(settings, epoch, SKSE_SETTINGS_UNSET_INT, args, 2).bits == 0);
    skse_classic_settings_close(settings);
    --inputs.profile[0];
    settings = open_settings(&inputs);
    assert(call(settings, epoch, SKSE_SETTINGS_GET_INT, args, 3).bits == 64);
    skse_classic_settings_close(settings);
}

static void check_storage_records(const SkseSettingsInputs *inputs) {
    static const SkseLoadedMod current[] = {
        {(const uint8_t *)"Skyrim.esm", sizeof "Skyrim.esm" - 1, 0, SKSE_LOADED_CLASSIC},
        {(const uint8_t *)"OwnedFixture.esp", sizeof "OwnedFixture.esp" - 1, 1, SKSE_LOADED_CLASSIC}
    };
    SkseClassicSettings *settings = open_settings(inputs);
    SksePluginRecordSet *captured = NULL;
    assert(skse_classic_storage_capture(settings, inputs->epoch + 1, current, 2, 4510, &captured) ==
           SKSE_SETTINGS_ARGUMENT && !captured);
    SkseSettingsStatus status = skse_classic_storage_capture(settings, inputs->epoch, current, 2, 4510, &captured);
    if (status) fprintf(stderr, "storage capture status=%u\n", status);
    assert(status == SKSE_SETTINGS_OK);
    owned_storage_expect(captured, false, false);
    SksePluginRecordSet *seeded = owned_storage_add_integer(captured);
    skse_plugin_record_set_close(captured);
    captured = NULL;
    skse_classic_settings_close(settings);

    settings = open_settings(inputs);
    assert(skse_classic_storage_restore(settings, inputs->epoch, current, 2, 4520, seeded, NULL) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_capture(settings, inputs->epoch, current, 2, 4530, &captured) == SKSE_SETTINGS_OK);
    owned_storage_expect(captured, false, true);
    skse_plugin_record_set_close(captured);
    captured = NULL;
    assert(skse_classic_storage_reset(settings, inputs->epoch + 1, current, 2, 4540) == SKSE_SETTINGS_ARGUMENT);
    assert(skse_classic_storage_reset(settings, inputs->epoch, current, 2, 4550) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_capture(settings, inputs->epoch, current, 2, 4560, &captured) == SKSE_SETTINGS_OK);
    owned_storage_expect(captured, false, false);
    skse_plugin_record_set_close(captured);
    skse_plugin_record_set_close(seeded);
    skse_classic_settings_close(settings);
}

static SkseClassicScalarResult call_storage(SkseClassicSettings *settings, uint64_t epoch,
    SkseStorageGlobalMethod method, const SkseClassicFormSnapshot *actor, const SkseClassicScalar *args, size_t count) {
    SkseClassicScalarResult value;
    SkseX86Result trace;
    uint64_t ticket = 0;
    SkseSettingsStatus status = actor ?
        skse_classic_storage_invoke_actor(settings, epoch, method, actor, args, count, 4560, &value, &ticket, &trace) :
        skse_classic_storage_invoke_global(settings, epoch, method, args, count, 4560, &value, &ticket, &trace);
    if (status) fprintf(stderr, "StorageUtil method=%u status=%u vm=%u ip=%08x address=%08x work=%u\n",
                        method, status, trace.status, trace.instruction_va, trace.fault_address, trace.work);
    assert(status == SKSE_SETTINGS_OK && trace.work && ticket);
    assert(skse_classic_settings_commit(settings, epoch, ticket) == SKSE_SETTINGS_OK);
    return value;
}

static void expect_storage(SkseClassicSettings *settings, uint64_t epoch, SkseStorageGlobalMethod method,
                           const SkseClassicFormSnapshot *actor, const SkseClassicScalar *args, size_t count,
                           SkseClassicScalar expected) {
    SkseClassicScalarResult value = call_storage(settings, epoch, method, actor, args, count);
    if (value.type != expected.type || value.bits != expected.bits)
        fprintf(stderr, "StorageUtil method=%u got type=%u bits=%08x expected type=%u bits=%08x\n",
                method, value.type, value.bits, expected.type, expected.bits);
    assert(value.type == expected.type && value.bits == expected.bits);
    if (expected.text) assert(!strcmp(value.text, expected.text));
}

static void expect_global(SkseClassicSettings *settings, uint64_t epoch, SkseStorageGlobalMethod method,
                          const SkseClassicScalar *args, size_t count, SkseClassicScalar expected) {
    expect_storage(settings, epoch, method, NULL, args, count, expected);
}

static void check_storage_edits(SkseClassicSettings *settings, uint64_t epoch, const SkseLoadedMod *base) {
    const struct {
        SkseStorageGlobalMethod pluck, set, resize, list_pluck, count;
        SkseClassicScalar stored, missing;
    } cases[] = {
        {SKSE_GLOBAL_PLUCK_INT, SKSE_GLOBAL_SET_INT, SKSE_GLOBAL_INT_LIST_RESIZE,
         SKSE_GLOBAL_INT_LIST_PLUCK, SKSE_GLOBAL_INT_LIST_COUNT, scalar(3, 71), scalar(3, (uint32_t)-9)},
        {SKSE_GLOBAL_PLUCK_FLOAT, SKSE_GLOBAL_SET_FLOAT, SKSE_GLOBAL_FLOAT_LIST_RESIZE,
         SKSE_GLOBAL_FLOAT_LIST_PLUCK, SKSE_GLOBAL_FLOAT_LIST_COUNT, scalar(4, 0xc0200000), scalar(4, 0x3f800000)},
        {SKSE_GLOBAL_PLUCK_STRING, SKSE_GLOBAL_SET_STRING, SKSE_GLOBAL_STRING_LIST_RESIZE,
         SKSE_GLOBAL_STRING_LIST_PLUCK, SKSE_GLOBAL_STRING_LIST_COUNT, string(title), string("missing")}
    };
    SkseClassicScalar args[4] = {scalar(SKSE_CLASSIC_CATALOG_FORM, 0), string("edit")};
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        args[2] = cases[i].stored;
        expect_global(settings, epoch, cases[i].set, args, 3, args[2]);
        args[2] = cases[i].missing;
        expect_global(settings, epoch, cases[i].pluck, args, 3, cases[i].stored);
        expect_global(settings, epoch, cases[i].pluck, args, 3, cases[i].missing);
        args[2] = scalar(3, SKSE_STORAGE_LIST_RESIZE_MAX);
        args[3] = cases[i].stored;
        expect_global(settings, epoch, cases[i].resize, args, 4, args[2]);
        const uint32_t invalid[] = {SKSE_STORAGE_LIST_RESIZE_MAX + 1, UINT32_MAX};
        for (unsigned j = 0; j < sizeof invalid / sizeof invalid[0]; ++j) {
            args[2].bits = invalid[j];
            SkseClassicScalarResult value = {.type = 3, .bits = 19};
            uint64_t ticket = 42;
            SkseX86Result trace;
            assert(skse_classic_storage_invoke_global(settings, epoch, cases[i].resize, args, 4,
                4560, &value, &ticket, &trace) == SKSE_SETTINGS_ARGUMENT);
            assert(!trace.work && value.type == 3 && value.bits == 19 && ticket == 42);
        }
        expect_global(settings, epoch, cases[i].count, args, 2, scalar(3, SKSE_STORAGE_LIST_RESIZE_MAX));
        args[2].bits = SKSE_STORAGE_LIST_RESIZE_MAX - 1;
        args[3] = cases[i].missing;
        expect_global(settings, epoch, cases[i].list_pluck, args, 4, cases[i].stored);
        expect_global(settings, epoch, cases[i].list_pluck, args, 4, cases[i].missing);
        expect_global(settings, epoch, cases[i].count, args, 2, args[2]);
        args[2].bits = 1;
        expect_global(settings, epoch, cases[i].resize, args, 4, scalar(3, (uint32_t)(2 - SKSE_STORAGE_LIST_RESIZE_MAX)));
    }
    args[2] = scalar(3, (uint32_t)-3);
    expect_global(settings, epoch, SKSE_GLOBAL_ADJUST_INT, args, 3, args[2]);
    expect_global(settings, epoch, SKSE_GLOBAL_ADJUST_INT, args, 3, scalar(3, (uint32_t)-6));
    args[3] = args[2];
    args[2] = scalar(3, 0);
    expect_global(settings, epoch, SKSE_GLOBAL_INT_LIST_ADJUST, args, 4, scalar(3, 68));
    args[2] = scalar(4, 0xbf000000); // -0.5
    expect_global(settings, epoch, SKSE_GLOBAL_ADJUST_FLOAT, args, 3, args[2]);
    expect_global(settings, epoch, SKSE_GLOBAL_ADJUST_FLOAT, args, 3, scalar(4, 0xbf800000));
    args[3] = args[2];
    args[2] = scalar(3, 0);
    expect_global(settings, epoch, SKSE_GLOBAL_FLOAT_LIST_ADJUST, args, 4, scalar(4, 0xc0400000));
    args[3] = scalar(3, 0);
    expect_global(settings, epoch, SKSE_GLOBAL_INT_LIST_RESIZE, args, 4, scalar(3, (uint32_t)-1));
    expect_global(settings, epoch, SKSE_GLOBAL_INT_LIST_COUNT, args, 2, scalar(3, 0));

    /* Arbitrary finite operands need not have a finite sum. Reject the
     * native's result and prevent the altered DLL state from being saved. */
    args[2] = scalar(4, 0x7f7fffff);
    expect_global(settings, epoch, SKSE_GLOBAL_SET_FLOAT, args, 3, args[2]);
    SkseClassicScalarResult value = {.type = 3, .bits = 19};
    uint64_t ticket = 42;
    SkseX86Result trace;
    assert(skse_classic_storage_invoke_global(settings, epoch, SKSE_GLOBAL_ADJUST_FLOAT, args, 3,
        4560, &value, &ticket, &trace) == SKSE_SETTINGS_EXECUTION);
    assert(trace.status == SKSE_X86_OK && trace.work && value.type == 3 && value.bits == 19 && ticket == 42);
    SksePluginRecordSet *partial = NULL;
    assert(skse_classic_storage_capture(settings, epoch, base, 1, 4560, &partial) == SKSE_SETTINGS_RETIRED && !partial);
}

/* Exercise the DLL itself, including its duplicate rules. This 3.3 binary
 * returns the new element from ListSet. All three lists share a key. */
static void check_storage_lists(SkseSettingsInputs inputs, const uint8_t *pex, size_t size) {
    static const SkseLoadedMod base = {(const uint8_t *)"Skyrim.esm", 10, 0, SKSE_LOADED_CLASSIC};
    const struct {
        SkseStorageGlobalMethod add, count, get, set, clear, has, find, count_value, remove, remove_at, insert;
        SkseClassicScalar first, second;
    } cases[] = {
#define LIST_CASE(T) SKSE_GLOBAL_##T##_LIST_ADD, SKSE_GLOBAL_##T##_LIST_COUNT, SKSE_GLOBAL_##T##_LIST_GET, \
        SKSE_GLOBAL_##T##_LIST_SET, SKSE_GLOBAL_##T##_LIST_CLEAR, SKSE_GLOBAL_##T##_LIST_HAS, \
        SKSE_GLOBAL_##T##_LIST_FIND, SKSE_GLOBAL_##T##_LIST_COUNT_VALUE, SKSE_GLOBAL_##T##_LIST_REMOVE, \
        SKSE_GLOBAL_##T##_LIST_REMOVE_AT, SKSE_GLOBAL_##T##_LIST_INSERT
        {LIST_CASE(INT), scalar(3, (uint32_t)-24), scalar(3, 42)},
        {LIST_CASE(FLOAT), scalar(4, 0xc0200000), scalar(4, 0x3fc00000)},
        {LIST_CASE(STRING), string(title), string("other")}
#undef LIST_CASE
    };
    const unsigned types = sizeof cases / sizeof cases[0];
    SkseClassicSettings *settings = open_settings(&inputs);
    assert(skse_classic_storage_enable_globals(settings, inputs.epoch, pex, size) == SKSE_SETTINGS_OK);
    SkseClassicScalar args[4] = {scalar(SKSE_CLASSIC_CATALOG_FORM, 0), string("listkey")};
    for (unsigned i = 0; i < types; ++i) {
        expect_global(settings, inputs.epoch, cases[i].count, args, 2, scalar(3, 0));
        args[2] = cases[i].first;
        args[3] = scalar(5, 0);
        expect_global(settings, inputs.epoch, cases[i].add, args, 4, scalar(3, 0));
        expect_global(settings, inputs.epoch, cases[i].add, args, 4, scalar(3, UINT32_MAX));
        args[3] = scalar(5, 1);
        expect_global(settings, inputs.epoch, cases[i].add, args, 4, scalar(3, 1));
        args[3] = scalar(5, 0);
        expect_global(settings, inputs.epoch, cases[i].count_value, args, 4, scalar(3, 2));
        args[2] = scalar(3, 1);
        args[3] = cases[i].second;
        expect_global(settings, inputs.epoch, cases[i].set, args, 4, cases[i].second);
        expect_global(settings, inputs.epoch, cases[i].insert, args, 4, scalar(5, 1));
    }
    SksePluginRecordSet *records = NULL;
    assert(skse_classic_storage_capture(settings, inputs.epoch, &base, 1, 4560, &records) == SKSE_SETTINGS_OK);
    skse_classic_settings_close(settings);
    ++inputs.epoch;
    settings = open_settings(&inputs);
    assert(skse_classic_storage_enable_globals(settings, inputs.epoch, pex, size) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_restore(settings, inputs.epoch, &base, 1, 4560, records, NULL) == SKSE_SETTINGS_OK);
    skse_plugin_record_set_close(records);
    for (unsigned i = 0; i < types; ++i) {
        expect_global(settings, inputs.epoch, cases[i].count, args, 2, scalar(3, 3));
        args[2] = scalar(3, 0);
        expect_global(settings, inputs.epoch, cases[i].get, args, 3, cases[i].first);
        args[2] = cases[i].second;
        expect_global(settings, inputs.epoch, cases[i].has, args, 3, scalar(5, 1));
        expect_global(settings, inputs.epoch, cases[i].find, args, 3, scalar(3, 1));
        args[3] = scalar(5, 0);
        /* With one removal from [first, second, second], the 3.3 string
         * method reports 2. All three lists keep [first, second]. */
        const bool strings = args[2].type == 2;
        expect_global(settings, inputs.epoch, cases[i].remove, args, 4, scalar(3, strings ? 2 : 1));
        expect_global(settings, inputs.epoch, cases[i].count, args, 2, scalar(3, 2));
        args[2] = scalar(3, 0);
        expect_global(settings, inputs.epoch, cases[i].remove_at, args, 3, scalar(5, 1));
        expect_global(settings, inputs.epoch, cases[i].get, args, 3, cases[i].second);
        expect_global(settings, inputs.epoch, cases[i].clear, args, 2, scalar(3, 1));
        expect_global(settings, inputs.epoch, cases[i].count, args, 2, scalar(3, 0));
    }
    check_storage_edits(settings, inputs.epoch, &base);
    skse_classic_settings_close(settings);
}

static void check_storage_globals(SkseSettingsInputs inputs, uint8_t *pex, size_t size) {
    static const SkseLoadedMod base = {(const uint8_t *)"Skyrim.esm", sizeof "Skyrim.esm" - 1, 0, SKSE_LOADED_CLASSIC};
    const struct {
        SkseStorageGlobalMethod get, set, has, unset;
        SkseClassicScalar fallback, value;
    } cases[] = {
        {SKSE_GLOBAL_GET_INT, SKSE_GLOBAL_SET_INT, SKSE_GLOBAL_HAS_INT, SKSE_GLOBAL_UNSET_INT,
         scalar(3, 73), scalar(3, (uint32_t)-731)},
        {SKSE_GLOBAL_GET_FLOAT, SKSE_GLOBAL_SET_FLOAT, SKSE_GLOBAL_HAS_FLOAT, SKSE_GLOBAL_UNSET_FLOAT,
         scalar(4, 0x3f800000), scalar(4, 0xc0200000)},
        {SKSE_GLOBAL_GET_STRING, SKSE_GLOBAL_SET_STRING, SKSE_GLOBAL_HAS_STRING, SKSE_GLOBAL_UNSET_STRING,
         string(""), string(title)}
    };
    const unsigned types = sizeof cases / sizeof cases[0];
    uint64_t epoch = inputs.epoch, ticket = 567;
    SkseClassicSettings *settings = open_settings(&inputs);
    SkseClassicScalarResult value = {.bits = 73};
    SkseClassicScalar args[] = {scalar(SKSE_CLASSIC_CATALOG_FORM, 0), string("classicvalue"), cases[0].value};
    assert(!skse_classic_storage_has_globals(settings, epoch));
    assert(skse_classic_storage_invoke_global(settings, epoch, SKSE_GLOBAL_GET_INT, args, 3, 4560,
        &value, &ticket, NULL) == SKSE_SETTINGS_SIGNATURE);
    pex[10] ^= 1;
    assert(skse_classic_storage_enable_globals(settings, epoch, pex, size) == SKSE_SETTINGS_VERSION);
    pex[10] ^= 1;
    assert(!skse_classic_storage_has_globals(settings, epoch));
    assert(skse_classic_storage_enable_globals(settings, epoch, pex, size) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_has_globals(settings, epoch) && !skse_classic_storage_has_globals(settings, epoch + 1));
    assert(skse_classic_storage_invoke_global(settings, epoch + 1, SKSE_GLOBAL_SET_INT, args, 3, 4560,
        &value, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    assert(skse_classic_storage_invoke_global(settings, epoch, SKSE_GLOBAL_HAS_INT, args, 3, 4560,
        &value, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    args[0].bits = 0x0101d9a9;
    assert(skse_classic_storage_invoke_global(settings, epoch, SKSE_GLOBAL_SET_INT, args, 3, 4560,
        &value, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    args[0].bits = 0;
    args[2] = string(title);
    --args[2].text_size;
    assert(skse_classic_storage_invoke_global(settings, epoch, SKSE_GLOBAL_SET_STRING, args, 3, 4560,
        &value, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    args[2] = scalar(4, 0x7fc00000);
    assert(skse_classic_storage_invoke_global(settings, epoch, SKSE_GLOBAL_SET_FLOAT, args, 3, 4560,
        &value, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    assert(ticket == 567 && value.bits == 73);

    for (unsigned i = 0; i < types; ++i) {
        expect_global(settings, epoch, cases[i].has, args, 2, scalar(5, 0));
        args[2] = cases[i].fallback;
        expect_global(settings, epoch, cases[i].get, args, 3, args[2]);
        args[2] = cases[i].value;
        expect_global(settings, epoch, cases[i].set, args, 3, args[2]);
        expect_global(settings, epoch, cases[i].has, args, 2, scalar(5, 1));
    }
    /* The same key can belong to both a profile JSON and a saved world.
     * Loading earlier world records must leave the newer profile setting alone. */
    SkseClassicScalar json[] = {string("worldcheck"), args[1], scalar(3, 81)};
    const SkseClassicScalar save[] = {json[0], scalar(5, 0)};
    assert(call(settings, epoch, SKSE_SETTINGS_SET_INT, json, 3).bits == 81);
    assert(call(settings, epoch, SKSE_SETTINGS_SAVE, save, 2).bits == 1);
    SksePluginRecordSet *records = NULL;
    assert(skse_classic_storage_capture(settings, epoch, &base, 1, 4560, &records) == SKSE_SETTINGS_OK);
    assert(skse_plugin_record_set_uid(records) == SKSE_CLASSIC_STORAGE_UID && skse_plugin_record_set_count(records) == 4);
    json[2] = scalar(3, 82);
    assert(call(settings, epoch, SKSE_SETTINGS_SET_INT, json, 3).bits == 82);
    assert(call(settings, epoch, SKSE_SETTINGS_SAVE, save, 2).bits == 1);
    assert(skse_classic_storage_reset(settings, epoch, &base, 1, 4560) == SKSE_SETTINGS_OK);
    for (unsigned i = 0; i < types; ++i)
        expect_global(settings, epoch, cases[i].has, args, 2, scalar(5, 0));
    skse_classic_settings_close(settings);

    epoch = ++inputs.epoch;
    settings = open_settings(&inputs);
    assert(skse_classic_storage_enable_globals(settings, epoch, pex, size) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_restore(settings, epoch, &base, 1, 4560, records, NULL) == SKSE_SETTINGS_OK);
    skse_plugin_record_set_close(records);
    records = NULL;
    json[2] = scalar(3, 0);
    assert(call(settings, epoch, SKSE_SETTINGS_GET_INT, json, 3).bits == 82);
    args[1] = string("ClassicValue"); // The DLL treats key names case-insensitively.
    for (unsigned i = 0; i < types; ++i) {
        args[2] = cases[i].fallback;
        expect_global(settings, epoch, cases[i].has, args, 2, scalar(5, 1));
        expect_global(settings, epoch, cases[i].get, args, 3, cases[i].value);
        expect_global(settings, epoch, cases[i].unset, args, 2, scalar(5, 1));
        expect_global(settings, epoch, cases[i].has, args, 2, scalar(5, 0));
        expect_global(settings, epoch, cases[i].get, args, 3, args[2]);
    }
    args[2] = cases[0].value;
    assert(skse_classic_storage_invoke_global(settings, epoch, SKSE_GLOBAL_SET_INT, args, 3, 4560,
        &value, &ticket, NULL) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_capture(settings, epoch, &base, 1, 4560, &records) == SKSE_SETTINGS_ARGUMENT && !records);
    skse_classic_settings_discard(settings, epoch, ticket);
    assert(!skse_classic_storage_has_globals(settings, epoch));
    assert(skse_classic_storage_invoke_global(settings, epoch, SKSE_GLOBAL_GET_INT, args, 3, 4560,
        &value, &ticket, NULL) == SKSE_SETTINGS_RETIRED);
    skse_classic_settings_close(settings);
    check_storage_lists(inputs, pex, size);
}

static uint32_t keyword_call(SkseClassicSettings *settings, uint64_t epoch, SkseStorageKeywordMethod method,
                             const SkseClassicFormSnapshot *keyword, const char *key, uint32_t bits) {
    SkseClassicScalarResult value;
    SkseX86Result trace;
    uint64_t ticket = 0;
    SkseSettingsStatus status = skse_classic_storage_invoke_keyword(settings, epoch, method, keyword,
        key, strlen(key) + 1, bits, 4560, &value, &ticket, &trace);
    if (status) fprintf(stderr, "StorageUtil keyword call failed: status=%u vm=%u\n", status, trace.status);
    assert(status == SKSE_SETTINGS_OK && trace.work && ticket && value.type == 3);
    assert(skse_classic_settings_commit(settings, epoch, ticket) == SKSE_SETTINGS_OK);
    return value.bits;
}

static void check_storage_keyword(SkseSettingsInputs inputs, uint8_t *storage_pex, size_t pex_size) {
    static const SkseLoadedMod active[] = {
        {(const uint8_t *)"Skyrim.esm", sizeof "Skyrim.esm" - 1, 0, SKSE_LOADED_CLASSIC},
        {(const uint8_t *)"Chesko_WearableLantern.esp", sizeof "Chesko_WearableLantern.esp" - 1, 1, SKSE_LOADED_CLASSIC},
        {(const uint8_t *)"Other.esp", sizeof "Other.esp" - 1, 2, SKSE_LOADED_CLASSIC}
    };
    SkseLoadedMod reordered[] = {active[0], active[2], active[1]};
    reordered[1].index = 1;
    reordered[2].index = 2;
    const SkseClassicFormSnapshot original = {0x0101d9a9, 4, UINT64_C(0xffff0101d9a9)};
    const SkseClassicFormSnapshot moved = {0x0201d9a9, 4, UINT64_C(0xffff0201d9a9)};
    static const char first[] = "4660___Skyrim.esm", second[] = "5921___Other.esp", absent[] = "88___Other.esp";
    const uint32_t fallback = UINT32_MAX;
    SkseClassicSettings *settings = open_settings(&inputs);
    uint64_t ticket = 567;
    SkseClassicScalarResult value = {.type = 3, .bits = 73};
    assert(skse_classic_storage_invoke_keyword(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_GET_INT,
        &original, first, sizeof first, fallback, 4560, &value, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    assert(skse_classic_storage_enable_keyword(settings, inputs.epoch, storage_pex, pex_size, &active[2]) ==
        SKSE_SETTINGS_ARGUMENT);
    storage_pex[10] ^= 1;
    assert(skse_classic_storage_enable_keyword(settings, inputs.epoch, storage_pex, pex_size, &active[1]) ==
        SKSE_SETTINGS_VERSION);
    storage_pex[10] ^= 1;
    assert(skse_classic_storage_enable_keyword(settings, inputs.epoch, storage_pex, pex_size, &active[1]) ==
        SKSE_SETTINGS_OK);
    assert(skse_classic_storage_enable_keyword(settings, inputs.epoch, storage_pex, pex_size, &reordered[2]) ==
        SKSE_SETTINGS_ARGUMENT);
    assert(!skse_classic_storage_has_globals(settings, inputs.epoch));
    assert(skse_classic_storage_enable_globals(settings, inputs.epoch, storage_pex, pex_size) == SKSE_SETTINGS_OK);
    SkseClassicFormSnapshot wrong = original;
    wrong.type = 0x3e;
    assert(skse_classic_storage_invoke_keyword(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_SET_INT,
        &wrong, first, sizeof first, 3, 4560, &value, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    wrong = original;
    wrong.handle ^= 1;
    assert(skse_classic_storage_invoke_keyword(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_SET_INT,
        &wrong, first, sizeof first, 3, 4560, &value, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    wrong = original;
    wrong.id ^= 1;
    wrong.handle ^= 1;
    assert(skse_classic_storage_invoke_keyword(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_SET_INT,
        &wrong, first, sizeof first, 3, 4560, &value, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    assert(skse_classic_storage_invoke_keyword(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_SET_INT,
        &moved, first, sizeof first, 3, 4560, &value, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    assert(ticket == 567 && value.type == 3 && value.bits == 73);
    /* The same key on None and the verified Keyword must stay separate,
     * including when the Keyword owner moves in the next world. */
    SkseClassicScalar global[] = {scalar(SKSE_CLASSIC_CATALOG_FORM, 0), string(first), scalar(3, 37)};
    expect_global(settings, inputs.epoch, SKSE_GLOBAL_SET_INT, global, 3, global[2]);
    global[2].bits = fallback;
    assert(keyword_call(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_GET_INT, &original, first, fallback) == fallback);
    assert(skse_classic_storage_invoke_keyword(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_SET_INT,
        &original, first, sizeof first, 1, 4560, &value, &ticket, NULL) == SKSE_SETTINGS_OK && value.bits == 1);
    SksePluginRecordSet *records = NULL;
    assert(skse_classic_storage_capture(settings, inputs.epoch, active, 3, 4560, &records) ==
           SKSE_SETTINGS_ARGUMENT && !records);
    const SkseClassicScalar json_test[] = {string(profile_path), string("brightness"), scalar(3, 13)};
    uint64_t unused_ticket;
    assert(skse_classic_settings_invoke(settings, inputs.epoch, SKSE_SETTINGS_GET_INT,
        json_test, 3, 4560, &value, &unused_ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    assert(skse_classic_settings_commit(settings, inputs.epoch, ticket) == SKSE_SETTINGS_OK);
    assert(keyword_call(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_GET_INT, &original, second, 33) == 33);
    assert(keyword_call(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_SET_INT, &original, second, 3) == 3);
    assert(keyword_call(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_GET_INT, &original, first, fallback) == 1);
    assert(keyword_call(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_GET_INT, &original, second, fallback) == 3);
    assert(skse_classic_storage_capture(settings, inputs.epoch, reordered, 3, 4560, &records) ==
           SKSE_SETTINGS_ARGUMENT && !records);
    assert(skse_classic_storage_capture(settings, inputs.epoch, active, 3, 4560, &records) == SKSE_SETTINGS_OK);
    assert(skse_plugin_record_set_uid(records) == SKSE_CLASSIC_STORAGE_UID);
    assert(skse_classic_storage_reset(settings, inputs.epoch, active, 3, 4560) == SKSE_SETTINGS_OK);
    assert(keyword_call(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_GET_INT, &original, first, fallback) == fallback);
    skse_classic_settings_close(settings);

    ++inputs.epoch;
    settings = open_settings(&inputs);
    assert(skse_classic_storage_enable_keyword(settings, inputs.epoch, storage_pex, pex_size, &reordered[2]) ==
        SKSE_SETTINGS_OK);
    assert(skse_classic_storage_enable_globals(settings, inputs.epoch, storage_pex, pex_size) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_restore(settings, inputs.epoch, reordered, 3, 4560, records, NULL) == SKSE_SETTINGS_OK);
    expect_global(settings, inputs.epoch, SKSE_GLOBAL_GET_INT, global, 3, scalar(3, 37));
    assert(keyword_call(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_GET_INT, &moved, first, fallback) == 1);
    assert(keyword_call(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_GET_INT, &moved, second, fallback) == 3);
    assert(keyword_call(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_GET_INT, &moved, absent, fallback) == fallback);
    assert(call(settings, inputs.epoch, SKSE_SETTINGS_GET_INT, json_test, 3).bits == 39);
    assert(skse_classic_storage_invoke_keyword(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_SET_INT,
        &moved, first, sizeof first, 2, 4560, &value, &ticket, NULL) == SKSE_SETTINGS_OK);
    skse_classic_settings_discard(settings, inputs.epoch, ticket);
    assert(skse_classic_storage_invoke_keyword(settings, inputs.epoch, SKSE_STORAGE_KEYWORD_GET_INT,
        &moved, first, sizeof first, fallback, 4560, &value, &ticket, NULL) == SKSE_SETTINGS_RETIRED);
    skse_classic_settings_close(settings);
    skse_plugin_record_set_close(records);
}

static void actor_lists(SkseClassicSettings *settings, uint64_t epoch, const SkseClassicFormSnapshot *player,
                        bool reading) {
    const SkseStorageGlobalMethod add[] = {SKSE_GLOBAL_INT_LIST_ADD, SKSE_GLOBAL_FLOAT_LIST_ADD, SKSE_GLOBAL_STRING_LIST_ADD};
    const SkseStorageGlobalMethod get[] = {SKSE_GLOBAL_INT_LIST_GET, SKSE_GLOBAL_FLOAT_LIST_GET, SKSE_GLOBAL_STRING_LIST_GET};
    SkseClassicScalar args[] = {scalar(SKSE_CLASSIC_CATALOG_FORM, 0), string("actorvalue"), {0}, scalar(5, 0)};
    for (unsigned scope = 0; scope < 2; ++scope) {
        const SkseClassicFormSnapshot *actor = scope ? player : NULL;
        for (unsigned i = 0; i < 4; ++i) {
            char name[32];
            snprintf(name, sizeof name, "list item %u.%u", scope, i);
            const float fraction = (scope ? -54.25f : -81.25f) + i * 0.125f;
            uint32_t bits;
            memcpy(&bits, &fraction, sizeof bits);
            const SkseClassicScalar items[] = {scalar(3, i + (scope ? 13 : 8)), scalar(4, bits), string(name)};
            for (unsigned t = 0; t < 3; ++t) {
                args[2] = reading ? scalar(3, i) : items[t];
                if (!reading) expect_storage(settings, epoch, add[t], actor, args, 4, scalar(3, i));
                else if (t == 1 && !i && !scope) {
                    /* The DLL reads its decimal -81.25 one binary32 step toward zero. */
                    SkseClassicScalarResult value = call_storage(settings, epoch, get[t], actor, args, 3);
                    assert(value.type == 4 && value.bits >= bits - 1 && value.bits <= bits + 1);
                } else expect_storage(settings, epoch, get[t], actor, args, 3, items[t]);
            }
        }
    }
}

static void check_storage_actors(SkseSettingsInputs inputs, const uint8_t *pex, size_t size) {
    static const char *const names[] = {
        "Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm",
        "ExampleA.esp", "ExampleB.esp", "ExampleC.esp", "ExampleD.esp", "ExampleE.esp",
        "Chesko_WearableLantern.esp", "Actors.esp"
    };
    enum { ModCount = sizeof names / sizeof names[0] };
    SkseLoadedMod mods[ModCount];
    for (unsigned i = 0; i < ModCount; ++i)
        mods[i] = (SkseLoadedMod){(const uint8_t *)names[i], strlen(names[i]), i, SKSE_LOADED_CLASSIC};
    const SkseClassicFormSnapshot player = {0x14, 0x3e, UINT64_C(0xffff00000014)};
    const SkseClassicFormSnapshot actor = {0x0b001234, 0x3e, UINT64_C(0xffff0b001234)};
    const SkseClassicFormSnapshot keyword = {0x0a01d9a9, 4, UINT64_C(0xffff0a01d9a9)};
    const SkseClassicFormSnapshot invalid[] = {
        {0x14, 0x3d, UINT64_C(0xffff00000014)}, {0x14, 0x3e, UINT64_C(0xffff00000015)},
        {0, 0x3e, UINT64_C(0xffff00000000)}, {0xff001234, 0x3e, UINT64_C(0xffffff001234)}
    };
    SkseClassicSettings *settings = open_settings(&inputs);
    uint64_t epoch = inputs.epoch, ticket = 567;
    SkseClassicScalarResult value = {.bits = 73};
    SkseClassicScalar args[] = {scalar(SKSE_CLASSIC_CATALOG_FORM, 0), string("actorvalue"), scalar(3, 11)};
    assert(skse_classic_storage_invoke_actor(settings, epoch, SKSE_GLOBAL_SET_INT, &player, args, 3, 4560,
        &value, &ticket, NULL) == SKSE_SETTINGS_SIGNATURE);
    assert(skse_classic_storage_enable_globals(settings, epoch, pex, size) == SKSE_SETTINGS_OK);
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; ++i)
        assert(skse_classic_storage_invoke_actor(settings, epoch, SKSE_GLOBAL_SET_INT, &invalid[i], args, 3, 4560,
            &value, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    args[0].bits = player.id;
    assert(skse_classic_storage_invoke_actor(settings, epoch, SKSE_GLOBAL_SET_INT, &player, args, 3, 4560,
        &value, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    assert(value.bits == 73 && ticket == 567);
    args[0].bits = 0;
    expect_global(settings, epoch, SKSE_GLOBAL_SET_INT, args, 3, args[2]);
    expect_storage(settings, epoch, SKSE_GLOBAL_HAS_INT, &player, args, 2, scalar(5, 0));
    args[2] = scalar(3, (uint32_t)-731);
    expect_storage(settings, epoch, SKSE_GLOBAL_SET_INT, &player, args, 3, args[2]);
    args[2] = scalar(4, 0xc0200000);
    expect_storage(settings, epoch, SKSE_GLOBAL_SET_FLOAT, &player, args, 3, args[2]);
    args[2] = string(title);
    expect_storage(settings, epoch, SKSE_GLOBAL_SET_STRING, &player, args, 3, args[2]);
    actor_lists(settings, epoch, &player, false);
    SksePluginRecordSet *records = NULL;
    assert(skse_classic_storage_capture(settings, epoch, mods, ModCount, 4560, &records) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_reset(settings, epoch, mods, ModCount, 4560) == SKSE_SETTINGS_OK);
    expect_storage(settings, epoch, SKSE_GLOBAL_HAS_INT, &player, args, 2, scalar(5, 0));
    skse_classic_settings_close(settings);

    /* A fresh session can restore the player from a new independent proof. */
    settings = open_settings(&inputs);
    assert(skse_classic_storage_enable_globals(settings, epoch, pex, size) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_restore_actors(settings, epoch, mods, ModCount, 4560,
        records, NULL, &player, 1) == SKSE_SETTINGS_OK);
    skse_plugin_record_set_close(records);
    records = NULL;
    args[2] = string("");
    expect_storage(settings, epoch, SKSE_GLOBAL_GET_STRING, &player, args, 3, string(title));
    args[2] = scalar(4, 0);
    expect_storage(settings, epoch, SKSE_GLOBAL_GET_FLOAT, &player, args, 3, scalar(4, 0xc0200000));
    args[2] = scalar(3, 0);
    actor_lists(settings, epoch, &player, true);
    expect_storage(settings, epoch, SKSE_GLOBAL_GET_INT, &player, args, 3, scalar(3, (uint32_t)-731));
    expect_storage(settings, epoch, SKSE_GLOBAL_UNSET_STRING, &player, args, 2, scalar(5, 1));
    expect_storage(settings, epoch, SKSE_GLOBAL_UNSET_FLOAT, &player, args, 2, scalar(5, 1));
    assert(skse_classic_storage_enable_keyword(settings, epoch, pex, size, &mods[10]) == SKSE_SETTINGS_OK);
    assert(keyword_call(settings, epoch, SKSE_STORAGE_KEYWORD_SET_INT, &keyword, args[1].text, 3) == 3);
    args[2].bits = 42;
    expect_storage(settings, epoch, SKSE_GLOBAL_SET_INT, &actor, args, 3, args[2]);
    assert(skse_classic_storage_capture(settings, epoch, mods, ModCount, 4560, &records) == SKSE_SETTINGS_OK);
    skse_classic_settings_close(settings);

    /* The DLL remaps the NPC and Keyword. Supply current IDs in reverse
     * order to exercise lookup sorting, and exclude any previous proofs. */
    epoch = ++inputs.epoch;
    settings = open_settings(&inputs);
    SkseLoadedMod moved[ModCount];
    memcpy(moved, mods, sizeof moved);
    moved[10] = mods[11];
    moved[11] = mods[10];
    moved[10].index = 10;
    moved[11].index = 11;
    const SkseClassicFormSnapshot proofs[] = {{0x0a001234, 0x3e, UINT64_C(0xffff0a001234)}, player};
    const SkseClassicFormSnapshot moved_keyword = {0x0b01d9a9, 4, UINT64_C(0xffff0b01d9a9)};
    assert(skse_classic_storage_enable_globals(settings, epoch, pex, size) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_enable_keyword(settings, epoch, pex, size, &moved[11]) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_restore_actors(settings, epoch, moved, ModCount, 4560,
        records, NULL, proofs, 2) == SKSE_SETTINGS_OK);
    const SkseClassicFormSnapshot duplicate[] = {player, player};
    const SkseClassicFormSnapshot unloaded = {0x0c001234, 0x3e, UINT64_C(0xffff0c001234)};
    const SkseClassicFormSnapshot collision = {moved_keyword.id, 0x3e, moved_keyword.handle};
    assert(skse_classic_storage_restore_actors(settings, epoch, moved, ModCount, 4560, records, NULL, duplicate, 2) ==
           SKSE_SETTINGS_ARGUMENT);
    assert(skse_classic_storage_restore_actors(settings, epoch, moved, ModCount, 4560, records, NULL, &unloaded, 1) ==
           SKSE_SETTINGS_ARGUMENT);
    assert(skse_classic_storage_restore_actors(settings, epoch, moved, ModCount, 4560, records, NULL, &collision, 1) ==
           SKSE_SETTINGS_ARGUMENT);
    assert(skse_classic_storage_restore_actors(settings, epoch, moved, ModCount, 4560, records, NULL, proofs,
        SKSE_CLASSIC_LOAD_FORMS_MAX) == SKSE_SETTINGS_ARGUMENT); // No room for the bound Keyword.
    moved[0] = (SkseLoadedMod){(const uint8_t *)"Other.esm", sizeof "Other.esm" - 1, 0, SKSE_LOADED_CLASSIC};
    assert(skse_classic_storage_restore_actors(settings, epoch, moved, ModCount, 4560, records, NULL, proofs, 2) ==
           SKSE_SETTINGS_ARGUMENT);
    moved[0] = mods[0];
    args[2].bits = 0;
    expect_global(settings, epoch, SKSE_GLOBAL_GET_INT, args, 3, scalar(3, 11));
    expect_storage(settings, epoch, SKSE_GLOBAL_GET_INT, &player, args, 3, scalar(3, (uint32_t)-731));
    expect_storage(settings, epoch, SKSE_GLOBAL_GET_INT, proofs, args, 3, scalar(3, 42));
    assert(keyword_call(settings, epoch, SKSE_STORAGE_KEYWORD_GET_INT, &moved_keyword, args[1].text, 0) == 3);
    assert(skse_classic_storage_restore_actors(settings, epoch, moved, ModCount, 4560, records, NULL, &player, 1) ==
           SKSE_SETTINGS_EXECUTION);
    assert(!skse_classic_storage_has_globals(settings, epoch));
    SksePluginRecordSet *partial = NULL;
    assert(skse_classic_storage_capture(settings, epoch, moved, ModCount, 4560, &partial) == SKSE_SETTINGS_RETIRED && !partial);
    skse_classic_settings_close(settings);

    /* A failed Load cannot publish partial state or alter its input records. */
    settings = open_settings(&inputs);
    assert(skse_classic_storage_enable_globals(settings, epoch, pex, size) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_enable_keyword(settings, epoch, pex, size, &moved[11]) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_restore_actors(settings, epoch, moved, ModCount, 4560,
        records, NULL, proofs, 2) == SKSE_SETTINGS_OK);
    expect_storage(settings, epoch, SKSE_GLOBAL_GET_INT, proofs, args, 3, scalar(3, 42));
    actor_lists(settings, epoch, &player, true);

    /* Exceed the Save work limit. No replacement may escape, even when
     * the callback already wrote some records into its private stream. */
    SkseClassicScalar extra[] = {args[0], string("large"), scalar(4, 0xc2a28000), scalar(5, 1)};
    for (unsigned i = 0; i < 256; ++i)
        expect_storage(settings, epoch, SKSE_GLOBAL_FLOAT_LIST_ADD, &player, extra, 4, scalar(3, i));
    assert(skse_classic_storage_capture(settings, epoch, moved, ModCount, 4560, &partial) ==
           SKSE_SETTINGS_EXECUTION && !partial && !skse_classic_storage_has_globals(settings, epoch));
    skse_classic_settings_close(settings);
    settings = open_settings(&inputs);
    assert(skse_classic_storage_enable_globals(settings, epoch, pex, size) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_enable_keyword(settings, epoch, pex, size, &moved[11]) == SKSE_SETTINGS_OK);
    assert(skse_classic_storage_restore_actors(settings, epoch, moved, ModCount, 4560,
        records, NULL, proofs, 2) == SKSE_SETTINGS_OK);
    expect_storage(settings, epoch, SKSE_GLOBAL_FLOAT_LIST_COUNT, &player, extra, 2, scalar(3, 0));
    expect_storage(settings, epoch, SKSE_GLOBAL_GET_INT, &player, args, 3, scalar(3, (uint32_t)-731));
    expect_storage(settings, epoch, SKSE_GLOBAL_GET_INT, proofs, args, 3, scalar(3, 42));
    skse_plugin_record_set_close(records);
    skse_classic_settings_close(settings);
}

static void expect_json_list(SkseClassicSettings *settings, uint64_t epoch, SkseSettingsMethod method,
                             SkseClassicScalar *args, unsigned count, SkseClassicScalar expected) {
    SkseClassicScalarResult result = call(settings, epoch, method, args, count);
    if (result.type != expected.type || (expected.text ? strcmp(result.text, expected.text) : result.bits != expected.bits)) {
        fprintf(stderr, "JsonUtil method=%u got type=%u bits=%08x value=%s; expected type=%u bits=%08x value=%s\n",
                method, result.type, result.bits, result.text, expected.type, expected.bits, expected.text ? expected.text : "");
        abort();
    }
}

static void check_json_lists(const SkseSettingsInputs *inputs) {
    const struct {
        SkseSettingsMethod count, get, has, find, add, remove, remove_at;
        SkseClassicScalar item, other, empty;
    } cases[] = {
        {SKSE_SETTINGS_INT_LIST_COUNT, SKSE_SETTINGS_INT_LIST_GET, SKSE_SETTINGS_INT_LIST_HAS,
         SKSE_SETTINGS_INT_LIST_FIND, SKSE_SETTINGS_INT_LIST_ADD, SKSE_SETTINGS_INT_LIST_REMOVE,
         SKSE_SETTINGS_INT_LIST_REMOVE_AT, scalar(3, 71), scalar(3, 7), scalar(3, 0)},
        {SKSE_SETTINGS_STRING_LIST_COUNT, SKSE_SETTINGS_STRING_LIST_GET, SKSE_SETTINGS_STRING_LIST_HAS,
         SKSE_SETTINGS_STRING_LIST_FIND, SKSE_SETTINGS_STRING_LIST_ADD, SKSE_SETTINGS_STRING_LIST_REMOVE,
         SKSE_SETTINGS_STRING_LIST_REMOVE_AT, string("Iron Ring"), string("Frost"), string("")}
    };
    const uint64_t epoch = inputs->epoch;
    SkseClassicScalar args[] = {string("Sample/typedlists"), string("equipment"), scalar(3, 0), scalar(5, 1)};
    SkseClassicSettings *settings = open_settings(inputs);
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        args[2] = scalar(3, 0);
        expect_json_list(settings, epoch, cases[i].count, args, 2, scalar(3, 0));
        expect_json_list(settings, epoch, cases[i].get, args, 3, cases[i].empty);
        args[2] = cases[i].item;
        expect_json_list(settings, epoch, cases[i].find, args, 3, scalar(3, UINT32_MAX));
        expect_json_list(settings, epoch, cases[i].has, args, 3, scalar(5, 0));
        args[3] = scalar(5, 0);
        expect_json_list(settings, epoch, cases[i].add, args, 4, scalar(3, 0));
        expect_json_list(settings, epoch, cases[i].add, args, 4, scalar(3, UINT32_MAX));
        args[3] = scalar(5, 1);
        expect_json_list(settings, epoch, cases[i].add, args, 4, scalar(3, 1));
        expect_json_list(settings, epoch, cases[i].add, args, 4, scalar(3, 2));
        args[2] = cases[i].other;
        expect_json_list(settings, epoch, cases[i].add, args, 4, scalar(3, 3));
    }
    SkseClassicScalar save[] = {args[0], scalar(5, 0)};
    expect_json_list(settings, epoch, SKSE_SETTINGS_SAVE, save, 2, scalar(5, 1));
    skse_classic_settings_close(settings);
    settings = open_settings(inputs);
    expect_json_list(settings, epoch, SKSE_SETTINGS_LOAD, args, 1, scalar(5, 1));
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        args[2] = scalar(3, 3);
        expect_json_list(settings, epoch, cases[i].count, args, 2, scalar(3, 4));
        expect_json_list(settings, epoch, cases[i].get, args, 3, cases[i].other);
        if (cases[i].item.type == 2) {
            args[2] = string("iron ring");
            expect_json_list(settings, epoch, cases[i].has, args, 3, scalar(5, 1));
        }
        args[2] = cases[i].item;
        expect_json_list(settings, epoch, cases[i].has, args, 3, scalar(5, 1));
        expect_json_list(settings, epoch, cases[i].find, args, 3, scalar(3, 0));
        args[3] = scalar(5, 0);
        expect_json_list(settings, epoch, cases[i].remove, args, 4, scalar(3, 1));
        args[3] = scalar(5, 1);
        expect_json_list(settings, epoch, cases[i].remove, args, 4, scalar(3, 2));
        expect_json_list(settings, epoch, cases[i].remove, args, 4, scalar(3, 0));
        args[2] = scalar(3, 33);
        expect_json_list(settings, epoch, cases[i].remove_at, args, 3, scalar(5, 0));
        args[2] = scalar(3, 0);
        expect_json_list(settings, epoch, cases[i].remove_at, args, 3, scalar(5, 1));
        expect_json_list(settings, epoch, cases[i].count, args, 2, scalar(3, 0));
    }
    expect_json_list(settings, epoch, SKSE_SETTINGS_SAVE, save, 2, scalar(5, 1));
    skse_classic_settings_close(settings);
    settings = open_settings(inputs);
    expect_json_list(settings, epoch, SKSE_SETTINGS_LOAD, args, 1, scalar(5, 1));
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i)
        expect_json_list(settings, epoch, cases[i].count, args, 2, scalar(3, 0));
    skse_classic_settings_close(settings);
}

static void check_json_typed_edits(const SkseSettingsInputs *inputs) {
    const uint64_t epoch = inputs->epoch;
    SkseClassicSettings *settings = open_settings(inputs);
    SkseClassicScalar args[] = {string("Sample/edits"), string("shared"), scalar(3, 0), scalar(4, 0)};
    const SkseClassicScalar save[] = {args[0], scalar(5, 0)};
    expect_json_list(settings, epoch, SKSE_SETTINGS_LOAD, args, 1, scalar(5, 1));
    expect_json_list(settings, epoch, SKSE_SETTINGS_INT_LIST_GET, args, 3, scalar(3, 17));
    expect_json_list(settings, epoch, SKSE_SETTINGS_FLOAT_LIST_GET, args, 3, scalar(4, 0x3fc00000));
    expect_json_list(settings, epoch, SKSE_SETTINGS_STRING_LIST_GET, args, 3, string("Old"));
    SkseClassicScalarResult refused = {.bits = 19};
    uint64_t ticket = 17;
    args[3] = scalar(4, UINT32_C(0x7fc00000));
    assert(skse_classic_settings_invoke(settings, epoch, SKSE_SETTINGS_FLOAT_LIST_SET, args, 4, 0,
        &refused, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    args[3] = scalar(3, 123);
    assert(skse_classic_settings_invoke(settings, epoch, SKSE_SETTINGS_STRING_LIST_SET, args, 4, 0,
        &refused, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
    assert(refused.bits == 19 && ticket == 17);
    args[3] = scalar(4, 0xc0200000); /* -2.5 */
    expect_json_list(settings, epoch, SKSE_SETTINGS_FLOAT_LIST_SET, args, 4, args[3]);
    args[3] = string("New");
    expect_json_list(settings, epoch, SKSE_SETTINGS_STRING_LIST_SET, args, 4, args[3]);
    args[2] = scalar(3, 19);
    args[3] = string("Ignored");
    expect_json_list(settings, epoch, SKSE_SETTINGS_STRING_LIST_SET, args, 4, args[3]);
    args[2] = scalar(3, UINT32_MAX);
    args[3] = scalar(4, 0x40b00000);
    expect_json_list(settings, epoch, SKSE_SETTINGS_FLOAT_LIST_SET, args, 4, args[3]);
    assert(call(settings, epoch, SKSE_SETTINGS_SAVE, save, 2).bits == 1);
    skse_classic_settings_close(settings);
    settings = open_settings(inputs);
    expect_json_list(settings, epoch, SKSE_SETTINGS_LOAD, args, 1, scalar(5, 1));
    args[2] = scalar(3, 0);
    expect_json_list(settings, epoch, SKSE_SETTINGS_FLOAT_LIST_GET, args, 3, scalar(4, 0xc0200000));
    expect_json_list(settings, epoch, SKSE_SETTINGS_STRING_LIST_GET, args, 3, string("New"));
    expect_json_list(settings, epoch, SKSE_SETTINGS_FLOAT_LIST_CLEAR, args, 2, scalar(3, 2));
    expect_json_list(settings, epoch, SKSE_SETTINGS_FLOAT_LIST_CLEAR, args, 2, scalar(3, 0));
    expect_json_list(settings, epoch, SKSE_SETTINGS_STRING_LIST_COUNT, args, 2, scalar(3, 1));
    expect_json_list(settings, epoch, SKSE_SETTINGS_STRING_LIST_CLEAR, args, 2, scalar(3, 1));
    expect_json_list(settings, epoch, SKSE_SETTINGS_STRING_LIST_CLEAR, args, 2, scalar(3, 0));
    assert(call(settings, epoch, SKSE_SETTINGS_SAVE, save, 2).bits == 1);
    skse_classic_settings_close(settings);
    settings = open_settings(inputs);
    expect_json_list(settings, epoch, SKSE_SETTINGS_LOAD, args, 1, scalar(5, 1));
    expect_json_list(settings, epoch, SKSE_SETTINGS_INT_LIST_GET, args, 3, scalar(3, 17));
    expect_json_list(settings, epoch, SKSE_SETTINGS_STRING_LIST_COUNT, args, 2, scalar(3, 0));
    expect_json_list(settings, epoch, SKSE_SETTINGS_FLOAT_LIST_COUNT, args, 2, scalar(3, 0));
    skse_classic_settings_close(settings);
}

static void check_json_float_list(const SkseSettingsInputs *inputs) {
    SkseClassicSettings *settings = open_settings(inputs);
    const uint64_t epoch = inputs->epoch;
    SkseClassicScalar args[] = {string("floatlists"), string("equipment"), scalar(3, 0), scalar(5, 0)};
    expect_json_list(settings, epoch, SKSE_SETTINGS_LOAD, args, 1, scalar(5, 1));
    expect_json_list(settings, epoch, SKSE_SETTINGS_FLOAT_LIST_COUNT, args, 2, scalar(3, 3));
    expect_json_list(settings, epoch, SKSE_SETTINGS_FLOAT_LIST_GET, args, 3, scalar(4, 0x3fc00000));
    args[2] = scalar(3, 11);
    expect_json_list(settings, epoch, SKSE_SETTINGS_FLOAT_LIST_GET, args, 3, scalar(4, 0));
    expect_json_list(settings, epoch, SKSE_SETTINGS_FLOAT_LIST_REMOVE_AT, args, 3, scalar(5, 0));
    args[2] = scalar(3, 0);
    expect_json_list(settings, epoch, SKSE_SETTINGS_FLOAT_LIST_REMOVE_AT, args, 3, scalar(5, 1));
    expect_json_list(settings, epoch, SKSE_SETTINGS_FLOAT_LIST_COUNT, args, 2, scalar(3, 2));
    skse_classic_settings_close(settings);
}

static void check_startup_compatibility_list(const SkseSettingsInputs *inputs) {
    check_json_lists(inputs);
    static const uint32_t values[] = {0, 1, 100, 1000, 5555, UINT32_MAX, 123456};
    const char file[] = "../WearableLanternsData/startup_test_file";
    SkseClassicScalar list[] = {string(file), string("test_key"), scalar(3, 7), scalar(3, 0)};
    const SkseClassicScalar save[] = {string(file), scalar(5, 1)};
    SkseClassicSettings *settings = open_settings(inputs);
    assert(call(settings, inputs->epoch, SKSE_SETTINGS_INT_LIST_RESIZE, list, 4).type == 3);
    for (uint32_t i = 0; i < sizeof values / sizeof *values; ++i) {
        list[2].bits = i;
        list[3].bits = values[i];
        assert(call(settings, inputs->epoch, SKSE_SETTINGS_INT_LIST_SET, list, 4).type == 3);
    }
    assert(call(settings, inputs->epoch, SKSE_SETTINGS_SAVE, save, 2).bits == 1);
    skse_classic_settings_close(settings);

    settings = open_settings(inputs);
    assert(call(settings, inputs->epoch, SKSE_SETTINGS_LOAD, list, 1).bits == 1);
    assert(call(settings, inputs->epoch, SKSE_SETTINGS_INT_LIST_COUNT, list, 2).bits == 7);
    for (uint32_t i = 0; i < sizeof values / sizeof *values; ++i) {
        list[2].bits = i;
        assert(call(settings, inputs->epoch, SKSE_SETTINGS_INT_LIST_GET, list, 3).bits == values[i]);
    }
    assert(call(settings, inputs->epoch, SKSE_SETTINGS_INT_LIST_CLEAR, list, 2).type == 3);
    assert(call(settings, inputs->epoch, SKSE_SETTINGS_INT_LIST_COUNT, list, 2).bits == 0);
    assert(call(settings, inputs->epoch, SKSE_SETTINGS_INT_LIST_GET, list, 3).bits == 0);
    skse_classic_settings_close(settings);
}

#ifdef SKYRIM_TEST_CLASSIC_VALUES_ENGINE
typedef struct {
    SkseClassicSettings *writer;
    SkseSettingsInputs reader;
    uint64_t epoch, ticket;
    unsigned rejected;
} ValuesContext;

static bool stage_value(void *opaque, const SkseClassicDeclaration *row, const uint32_t *bits,
                        const char *const *strings, uint32_t *out, char *text, size_t capacity) {
    (void)text;
    (void)capacity;
    ValuesContext *context = opaque;
    SkseSettingsMethod method = !strcmp(row->name, "Save") ? SKSE_SETTINGS_SAVE : SKSE_SETTINGS_SET_INT;
    SkseClassicScalar arguments[3];
    for (size_t i = 0; i < row->count; ++i)
        arguments[i] = row->arguments[i] == 2 ? string(strings[i]) : scalar(row->arguments[i], bits[i]);
    SkseClassicScalarResult result = invoke(context->writer, context->epoch, method, arguments, row->count, &context->ticket);
    *out = result.bits;
    return result.type == row->result;
}

static bool acknowledge_value(void *opaque, const SkseClassicDeclaration *row) {
    ValuesContext *context = opaque;
    if (!strcmp(row->name, "Save")) {
        /* VM asks the provider to publish only after the new value is valid.
         * An independent reader still sees the previous committed file here. */
        assert(reopen_brightness(&context->reader) == 39);
        return false;
    }
    return skse_classic_settings_commit(context->writer, context->epoch, context->ticket) == SKSE_SETTINGS_OK;
}

static void discard_value(void *opaque) {
    ValuesContext *context = opaque;
    ++context->rejected;
    skse_classic_settings_discard(context->writer, context->epoch, context->ticket);
}

static void check_acknowledged_discard(SkseClassicSettings *writer, const SkseSettingsInputs *reader, uint64_t epoch) {
    static const SkseClassicDeclaration set_int = {
        .class_name = "JsonUtil", .name = "SetIntValue", .result = 3, .count = 3, .is_static = 1,
        .arguments = {2, 2, 3}
    }, save = {
        .class_name = "JsonUtil", .name = "Save", .result = 5, .count = 2, .is_static = 1, .arguments = {2, 5}
    };
    const SkseClassicDeclaration *const rows[] = {&set_int, &save};
    ValuesContext context = {.writer = writer, .reader = *reader, .epoch = epoch};
    classic_value_fixture_bind_acknowledged(rows, 2, stage_value, acknowledge_value, discard_value, &context);
    const uint32_t set_bits[] = {0, 0, 77}, save_bits[] = {0, 0};
    const char *const set_strings[] = {profile_path, "brightness", NULL}, *const save_strings[] = {profile_path, NULL};
    uint32_t result;
    assert(classic_value_fixture_run(0, set_bits, set_strings, &result, NULL, 0) && result == 77);
    result = 42;
    assert(!classic_value_fixture_run(1, save_bits, save_strings, &result, NULL, 0) && result == 42);
    assert(context.rejected == 1);
    classic_value_fixture_retire();
}
#endif

static void save_check(SkseSettingsInputs inputs) {
    SkseClassicSettings *writer = open_settings(&inputs);
    const uint64_t epoch = inputs.epoch;
    SkseClassicScalar brightness[] = {string(profile_path), string("brightness"), scalar(3, 3)};
    const SkseClassicScalar duration[] = {string(profile_path), string("duration"), scalar(4, 0x3fd00000)};
    const SkseClassicScalar profile_name[] = {string(profile_path), string("profile_name"), string(title)};
    const SkseClassicScalar save[] = {string(profile_path), scalar(5, 0)};
    const SkseClassicScalar invalid[] = {string("../WearableLanternsData/../../bad"), scalar(5, 0)};
    uint64_t ticket = 123;
    SkseClassicScalarResult value = {.type = 32, .bits = 452, .text = "original"};
    assert(skse_classic_settings_invoke(writer, epoch, SKSE_SETTINGS_SAVE, invalid, 2, 0, &value, &ticket, NULL)
        == SKSE_SETTINGS_ARGUMENT);
    assert(skse_classic_settings_invoke(writer, epoch + 1, SKSE_SETTINGS_SET_INT, brightness, 3, 0, &value, &ticket, NULL)
        == SKSE_SETTINGS_ARGUMENT);
    assert(ticket == 123 && value.type == 32 && value.bits == 452 && !strcmp(value.text, "original"));
    assert(call(writer, epoch, SKSE_SETTINGS_SET_INT, brightness, 3).bits == 3);
    assert(call(writer, epoch, SKSE_SETTINGS_SET_FLOAT, duration, 3).bits == 0x3fd00000);
    value = call(writer, epoch, SKSE_SETTINGS_SET_STRING, profile_name, 3);
    assert(value.type == 2 && !strcmp(value.text, title));
    value = invoke(writer, epoch, SKSE_SETTINGS_SAVE, save, 2, &ticket);
    assert(value.type == 5 && value.bits == 1);
    assert(skse_classic_settings_commit(writer, epoch + 1, ticket) == SKSE_SETTINGS_ARGUMENT);
    assert(skse_classic_settings_commit(writer, epoch, ticket - 1) == SKSE_SETTINGS_ARGUMENT);
    SkseSettingsInputs reader = inputs;
    ++reader.epoch;
    assert(reopen_brightness(&reader) == UINT32_MAX);
    assert(skse_classic_settings_commit(writer, epoch, ticket) == SKSE_SETTINGS_OK);
    assert(reopen_brightness(&reader) == 3);

    /* New writes reuse the closed virtual-file slot. More than 32 saves
     * exercises the refreshed callback budget with a real DLL. */
    for (uint32_t i = 4; i < 40; ++i) {
        brightness[2].bits = i;
        assert(call(writer, epoch, SKSE_SETTINGS_SET_INT, brightness, 3).bits == i);
        assert(call(writer, epoch, SKSE_SETTINGS_SAVE, save, 2).bits == 1);
    }
#ifdef SKYRIM_TEST_CLASSIC_VALUES_ENGINE
    check_acknowledged_discard(writer, &reader, epoch);
#else
    brightness[2].bits = 77;
    assert(call(writer, epoch, SKSE_SETTINGS_SET_INT, brightness, 3).bits == 77);
    assert(invoke(writer, epoch, SKSE_SETTINGS_SAVE, save, 2, &ticket).bits == 1);
    skse_classic_settings_discard(writer, epoch, ticket);
#endif
    assert(skse_classic_settings_commit(writer, epoch, ticket) == SKSE_SETTINGS_ARGUMENT);
    assert(skse_classic_settings_invoke(writer, epoch, SKSE_SETTINGS_GET_INT, brightness, 3, 0, &value, &ticket, NULL)
        == SKSE_SETTINGS_RETIRED);
    skse_classic_settings_close(writer);
    assert(reopen_brightness(&reader) == 39);
}

static void read_check(SkseSettingsInputs inputs) {
    assert(reopen_brightness(&inputs) == 39);
    SkseClassicSettings *reader = open_settings(&inputs);
    const SkseClassicScalar duration[] = {string(profile_path), string("duration"), scalar(4, 0)};
    const SkseClassicScalar profile_name[] = {string(profile_path), string("profile_name"), string("fallback")};
    uint64_t epoch = inputs.epoch;
    assert(call(reader, epoch, SKSE_SETTINGS_GET_FLOAT, duration, 3).bits == 0x3fd00000);
    SkseClassicScalarResult name = call(reader, epoch, SKSE_SETTINGS_GET_STRING, profile_name, 3);
    assert(name.type == 2 && !strcmp(name.text, title));
    skse_classic_settings_close(reader);
    inputs.profile[0] = 2;
    ++inputs.epoch;
    assert(reopen_brightness(&inputs) == UINT32_MAX);
}

static void base_file_check(const SkseSettingsInputs *inputs) {
    assert(reopen_brightness(inputs) == 208);
    SkseClassicSettings *writer = open_settings(inputs);
    const SkseClassicScalar brightness[] = {string(profile_path), string("brightness"), scalar(3, 77)};
    const SkseClassicScalar save[] = {string(profile_path), scalar(5, 0)};
    assert(call(writer, inputs->epoch, SKSE_SETTINGS_SET_INT, brightness, 3).bits == 77);
    uint64_t ticket = 51;
    SkseClassicScalarResult old_value = {.type = 3, .bits = 13};
    assert(skse_classic_settings_invoke(writer, inputs->epoch, SKSE_SETTINGS_SAVE, save, 2, 0,
        &old_value, &ticket, NULL) == SKSE_SETTINGS_STORAGE);
    assert(old_value.type == 3 && old_value.bits == 13 && ticket == 51);
    const SkseClassicScalar standard[] = {string("profile1"), string("brightness"), scalar(3, 77)};
    const SkseClassicScalar standard_save[] = {standard[0], scalar(5, 0)};
    assert(call(writer, inputs->epoch, SKSE_SETTINGS_GET_INT, standard, 3).bits == 208);
    assert(call(writer, inputs->epoch, SKSE_SETTINGS_SET_INT, standard, 3).bits == 77);
    assert(skse_classic_settings_invoke(writer, inputs->epoch, SKSE_SETTINGS_SAVE, standard_save, 2, 0,
        &old_value, &ticket, NULL) == SKSE_SETTINGS_STORAGE && ticket == 51);
    skse_classic_settings_close(writer);
}

static void selected_view_check(SkseSettingsInputs inputs) {
    static const char profile[] = "10000000-0000-4000-8000-000000000000";
    static const char *const packages[] = {"20000000-0000-4000-8000-000000000000"};
    SkyrimPapyrusInputs selected;
    assert(!skyrim_papyrus_inputs_open(inputs.game_fd, profile, packages, 1, &selected));
    inputs.dll = selected.dll;
    inputs.pex = selected.pex;
    inputs.dll_size = selected.dll_size;
    inputs.pex_size = selected.pex_size;
    inputs.game_fd = selected.game_fd;
    inputs.settings_fd = selected.settings_fd;
    memcpy(inputs.profile, selected.profile, sizeof inputs.profile);
    SkseClassicSettings *settings = open_settings(&inputs);
    skyrim_mods_release_papyrus_inputs(&selected);

    const SkseClassicScalar arguments[] = {string("../WearableLanternsData/common"), string("auto_load"), scalar(3, 0)};
    SkseClassicScalarResult value;
    assert(skse_classic_settings_prepare(settings, inputs.epoch, arguments, 4410, &value, NULL) == SKSE_SETTINGS_OK);
    assert(value.type == 3 && value.bits == 2);
    skse_classic_settings_close(settings);
}

static void check_bootstrap(const char *path, const char *sha, const uint8_t expected[8]) {
    uint8_t digest[32];
    assert(strlen(sha) == sizeof digest * 2);
    for (size_t i = 0; i < sizeof digest; ++i) {
        const char byte[] = {sha[i * 2], sha[i * 2 + 1], 0};
        digest[i] = (uint8_t)strtoul(byte, NULL, 16);
    }
    FILE *executable = fopen(path, "rb");
    assert(executable);
    SkseSettingsBootstrap state = {0};
    uint8_t actual[8] = {0}, block[16384];
    assert(!skse_classic_settings_copy_bootstrap(&state, digest, actual));
    uint64_t offset = 0;
    for (size_t size; (size = fread(block, 1, sizeof block, executable)); offset += size)
        skse_classic_settings_scan_bootstrap(&state, offset, block, size);
    assert(!ferror(executable) && fclose(executable) == 0);
    digest[0] ^= 1;
    assert(!skse_classic_settings_copy_bootstrap(&state, digest, actual));
    digest[0] ^= 1;
    assert(skse_classic_settings_copy_bootstrap(&state, digest, actual) && !memcmp(actual, expected, sizeof actual));
}

int main(int argc, char **argv) {
    assert(argc == 9 || (argc == 10 && (!strcmp(argv[6], "keyword") || !strcmp(argv[6], "globals") ||
                                       !strcmp(argv[6], "actors"))));
    SkseSettingsInputs inputs = {.epoch = 1, .profile = {1}, .uptime_ms = 4300};
    uint8_t *dll = read_file(argv[1], &inputs.dll_size);
    uint8_t *pex = read_file(argv[2], &inputs.pex_size);
    inputs.dll = dll;
    inputs.pex = pex;
    size_t size;
    uint8_t *boot = read_file(argv[3], &size);
    assert(size == sizeof inputs.bootstrap);
    memcpy(inputs.bootstrap, boot, size);
    free(boot);
    inputs.game_fd = open(argv[4], O_RDONLY | O_DIRECTORY);
    inputs.settings_fd = open(argv[5], O_RDONLY | O_DIRECTORY);
    assert(inputs.game_fd >= 0 && inputs.settings_fd >= 0);

    if (!strcmp(argv[6], "write")) {
        SkseClassicSettings *settings = NULL;
        check_bootstrap(argv[7], argv[8], inputs.bootstrap);
        SkseSettingsInputs invalid = inputs;
        invalid.settings_fd = invalid.game_fd;
        assert(skse_classic_settings_open(&invalid, &settings) == SKSE_SETTINGS_STORAGE && !settings);
        pex[10] ^= 1;
        assert(skse_classic_settings_open(&inputs, &settings) == SKSE_SETTINGS_VERSION && !settings);
        pex[10] ^= 1;
        dll[10] ^= 1;
        assert(skse_classic_settings_open(&inputs, &settings) == SKSE_SETTINGS_VERSION && !settings);
        dll[10] ^= 1;
        save_check(inputs);
    } else if (!strcmp(argv[6], "read")) {
        read_check(inputs);
#ifdef SKYRIM_TEST_PAPYRUSUTIL_SCALARS
    } else if (!strcmp(argv[6], "json-lists")) {
        extern void check_staged_json_lists(SkseClassicSettings *, uint64_t, const char *);
        SkseClassicSettings *settings = open_settings(&inputs);
        check_staged_json_lists(settings, inputs.epoch, argv[7]);
        skse_classic_settings_close(settings);
    } else if (!strcmp(argv[6], "util") || !strcmp(argv[6], "global-util") ||
               !strcmp(argv[6], "global-only") || !strcmp(argv[6], "global-combo")) {
        extern void check_settings_util(SkseClassicSettings *, uint64_t, bool, uint8_t *, size_t);
        SkseClassicSettings *settings = open_settings(&inputs);
        uint8_t *script = read_file(argv[7], &size);
        const bool globals = strcmp(argv[6], "util") != 0;
        const bool enable = globals ? strcmp(argv[6], "global-only") != 0 : strcmp(argv[8], "disabled") != 0;
        const bool keyword = globals ? !strcmp(argv[6], "global-combo") : enable && strcmp(argv[8], "enable");
        assert(!skse_classic_settings_has_util(settings, inputs.epoch));
        script[0] ^= 1;
        assert(skse_classic_settings_enable_util(settings, inputs.epoch, script, size) == SKSE_SETTINGS_VERSION);
        script[0] ^= 1;
        if (enable)
            assert(skse_classic_settings_enable_util(settings, inputs.epoch, script, size) == SKSE_SETTINGS_OK);
        free(script);
        assert(skse_classic_settings_has_util(settings, inputs.epoch) == enable);
        SkseClassicScalarResult result = {.bits = 7};
        uint64_t ticket = 42;
        if (enable) {
            SkseClassicScalar args[2] = {{.type = 5}, {.type = 4, .bits = 0x7fc00000}};
            assert(skse_classic_settings_invoke_util(settings, inputs.epoch, SKSE_UTIL_SIGN_FLOAT,
                args, 2, 0, &result, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
            args[1].bits = 0;
            args[0].bits = 2;
            assert(skse_classic_settings_invoke_util(settings, inputs.epoch, SKSE_UTIL_SIGN_FLOAT,
                args, 2, 0, &result, &ticket, NULL) == SKSE_SETTINGS_ARGUMENT);
        } else {
            assert(skse_classic_settings_invoke_util(settings, inputs.epoch, SKSE_UTIL_GET_VERSION,
                NULL, 0, 0, &result, &ticket, NULL) == SKSE_SETTINGS_SIGNATURE);
        }
        assert(result.bits == 7 && ticket == 42);
        size = 0;
        uint8_t *storage = globals || keyword ? read_file(argv[8], &size) : NULL;
        if (globals)
            assert(skse_classic_storage_enable_globals(settings, inputs.epoch, storage, size) == SKSE_SETTINGS_OK);
        check_settings_util(settings, inputs.epoch, enable, keyword ? storage : NULL, keyword ? size : 0);
        free(storage);
        skse_classic_settings_close(settings);
#endif
    } else if (!strcmp(argv[6], "standard")) {
        check_standard_settings(inputs);
    } else if (!strcmp(argv[6], "records")) {
        check_storage_records(&inputs);
    } else if (!strcmp(argv[6], "keyword") || !strcmp(argv[6], "globals") || !strcmp(argv[6], "actors")) {
        assert(argc == 10);
        uint8_t *storage_pex = read_file(argv[9], &size);
        if (!strcmp(argv[6], "keyword")) check_storage_keyword(inputs, storage_pex, size);
        else if (!strcmp(argv[6], "actors")) check_storage_actors(inputs, storage_pex, size);
        else check_storage_globals(inputs, storage_pex, size);
        free(storage_pex);
    } else if (!strcmp(argv[6], "typed-edits")) {
        check_json_typed_edits(&inputs);
    } else if (!strcmp(argv[6], "startup-list")) {
        check_startup_compatibility_list(&inputs);
    } else if (!strcmp(argv[6], "view")) {
        selected_view_check(inputs);
    } else {
        assert(!strcmp(argv[6], "base"));
        base_file_check(&inputs);
        check_json_float_list(&inputs);
    }
    close(inputs.settings_fd);
    close(inputs.game_fd);
    free(pex);
    free(dll);
    return 0;
}
