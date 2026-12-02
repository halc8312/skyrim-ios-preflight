/* SPDX-License-Identifier: GPL-3.0-only
 * Exercise the production DLL provider through the staged registration and
 * Run thunks. Only the surrounding Classic engine is simulated. */
#define FIXTURE_ORIGIN 0x10000
#define SKYRIM_TEST_CLASSIC_VALUES_ENGINE
#define SKYRIM_IOS_CLASSIC_SKSE 1
#define SKYRIM_IOS_MOD_HOOKS 1
int pc_guest_classic_dll_only;
#include "test_classic_papyrus_int0.c"
#include "classic_dll.h"
#include "classic_vm_epoch.h"

uint8_t *MEM = (uint8_t *)memory;
void test_classic_resident(const unsigned char *, size_t);

typedef struct { unsigned char *data; size_t size; } Asset;

static Asset asset(const char *name) {
    FILE *f = fopen(name, "rb");
    assert(f && !fseek(f, 0, SEEK_END));
    long length = ftell(f);
    assert(length > 0 && length <= 16 * 1024 * 1024 && !fseek(f, 0, SEEK_SET));
    Asset a = {malloc((size_t)length), (size_t)length};
    assert(a.data && fread(a.data, 1, a.size, f) == a.size && !fclose(f));
    return a;
}

static bool script(void *context, const char *class_name, const void **bytes, size_t *size) {
    const Asset *a = context;
    if (!a || !a->data) return false;
    assert(class_name && *class_name);
    *bytes = a->data;
    *size = a->size;
    return true;
}

static SkyrimDllReport prepare(Asset a, const char *name, const char *pex) {
    Asset decl = pex ? asset(pex) : (Asset){0};
    SkyrimDllReport r = skyrim_classic_dll_prepare(a.data, a.size, name, script, &decl);
    free(decl.data);
    return r;
}

static void apply(unsigned index, uint32_t input, bool success, uint32_t expected) {
    const uint32_t type = index == 1 ? 3 : 4;
    M32(STATE) = LIST;
    M32(STATE + 0x1c) = index;
    argument(0, type, input);
    if (index == 2) argument(1, 5, 1);
    uint32_t old_type = M32(RESULT), old_value = M32(RESULT + 4);
    const uint32_t object = objects[index + 1 - pc_guest_classic_dll_only];
    assert(run_values(M32(M32(object) + RUN_SLOT * 4), object, REGISTRY, RESULT) == success);
    assert(M32(RESULT) == (success ? type : old_type));
    assert(M32(RESULT + 4) == (success ? expected : old_value));
}

static void check_void(uint32_t failure_total) {
    pc_guest_classic_dll_only = 1;
    Asset dll = asset("accumulate.dll");
    assert(prepare(dll, "accumulate.dll", "wrong-result.pex").status == SKYRIM_DLL_NO_MATCH);
    SkyrimDllReport r = prepare(dll, "accumulate.dll", "Accumulate.pex");
    assert(r.status == SKYRIM_DLL_READY && r.functions == 1 && !r.skipped);
    free(dll.data);
    register_functions();
    assert(registrations == 1 && !strcmp(class_names[0], "Accumulate"));
    const uint32_t object = objects[0], thunk = M32(M32(object) + RUN_SLOT * 4);
    assert(M32(object + 0x14) == CLASSIC_VALUES_NONE);
    M32(STATE) = LIST;
    M32(STATE + 0x1c) = 1;
    const uint32_t old = intern_fixture_string("previous");
    const unsigned slot = (old - STRING_POOL) / STRING_BYTES;
    M32(RESULT) = CLASSIC_VALUES_STRING;
    M32(RESULT + 4) = old;
    argument(0, CLASSIC_VALUES_INT, 40);
    assert(run_values(thunk, object, REGISTRY, RESULT));
    assert(M32(RESULT) == CLASSIC_VALUES_NONE && !M32(RESULT + 4));
    assert(result_deletions == 1 && !string_refs[slot]);
    /* The private total persists across commits. Neither failure may
     * release the live result or allow another call to the same DLL. */
    M32(RESULT) = CLASSIC_VALUES_STRING;
    M32(RESULT + 4) = intern_fixture_string("keep");
    assert(M32(RESULT + 4) == old);
    argument(0, CLASSIC_VALUES_INT, failure_total - 40);
    assert(!run_values(thunk, object, REGISTRY, RESULT));
    r = skyrim_classic_dll_status(r.slot);
    assert(r.status == SKYRIM_DLL_FAILED && r.reason == SKYRIM_DLL_REASON_EXECUTION);
    assert(r.calls == 1 && r.errors == 1);
    argument(0, CLASSIC_VALUES_INT, 3);
    assert(!run_values(thunk, object, REGISTRY, RESULT));
    assert(M32(RESULT) == CLASSIC_VALUES_STRING && M32(RESULT + 4) == old);
    assert(result_deletions == 1 && string_refs[slot] == 1 && !strcmp(GSTR(old), "keep"));
    skyrim_classic_dll_retire();
}

int main(int argc, char **argv) {
    if (argc == 2 && (!strcmp(argv[1], "void-bad-payload") || !strcmp(argv[1], "void-failed-run"))) {
        check_void(!strcmp(argv[1], "void-bad-payload") ? 99 : 98);
        return 0;
    }
    assert(argc == 1 || (argc == 2 && !strcmp(argv[1], "dll-only")));
    pc_guest_classic_dll_only = argc == 2;
    PairedValueProvider settings = {.state.result_live = true, .key = CLASSIC_VALUE_PROVIDER_DEFAULT, .result = 47};
    const ClassicValueFunction method = {"JsonUtil", "ReadValue", 12, CLASSIC_VALUES_INT, 0, {0}};
    const ClassicValueRequest existing = {
        .epoch = FIXTURE_EPOCH, .functions = &method, .count = 1, .read_guest = read_values,
        .owns_frame = owns_paired_frame, .invoke = invoke_paired_value, .commit = commit_paired_value,
        .discard = discard_paired_value, .finished = finish_paired_value, .context = &settings,
    };
    assert(skse_classic_values_request(&existing));
    Asset unknown = asset("unknown.dll"), load = asset("load.dll");
    SkyrimDllReport unbound = prepare(unknown, "unknown.dll", "Counter.pex");
    assert(unbound.status == SKYRIM_DLL_UNSUPPORTED && unbound.reason == SKYRIM_DLL_REASON_IMPORT);
    assert(unbound.missing_library[0] && !strcmp(unbound.missing_symbol, "NoApi"));
    SkyrimDllReport stopped = prepare(load, "load.dll", "Counter.pex");
    assert(stopped.status == SKYRIM_DLL_UNSUPPORTED && stopped.reason == SKYRIM_DLL_REASON_CALLED_IMPORT);
    assert(!strcmp(stopped.missing_symbol, "Sleep") && !stopped.functions);
    free(unknown.data);
    free(load.data);
    if (getenv("SKYRIM_TEST_OWNED_PAPYRUS_ZIP")) {
        Asset owned = asset("StorageUtil.dll");
        SkyrimDllReport rejected = prepare(owned, "StorageUtil.dll", NULL);
        assert(rejected.status == SKYRIM_DLL_UNSUPPORTED && !rejected.missing_symbol[0]);
        assert(rejected.reason == SKYRIM_DLL_REASON_ENGINE || rejected.reason == SKYRIM_DLL_REASON_EXECUTION);
        free(owned.data);
    }
    Asset a = asset("first.dll"), b = asset("second.dll");
    test_classic_resident(a.data, a.size);
    assert(prepare(a, "first.dll", NULL).status == SKYRIM_DLL_NO_MATCH);
    assert(prepare(a, "first.dll", "wrong-type.pex").status == SKYRIM_DLL_NO_MATCH);
    SkyrimDllReport first = prepare(a, "first.dll", "Counter.pex");
    assert(first.status == SKYRIM_DLL_READY && first.slot == 0 && first.functions == 1);
    assert(first.deferred == 1 && !first.missing_symbol[0]);
    assert(prepare(a, "renamed.dll", "Counter.pex").status == SKYRIM_DLL_CONFLICT);
    SkyrimDllReport second = prepare(b, "second.dll", "Mirror.pex");
    assert(second.status == SKYRIM_DLL_READY && second.slot == 1 && second.functions == 1);
    assert(!second.deferred);
    Asset c = asset("third.dll"), d = asset("fourth.dll");
    assert(prepare(c, "third.dll", "Echo.pex").status == SKYRIM_DLL_READY);
    assert(prepare(d, "fourth.dll", "Invert.pex").status == SKYRIM_DLL_READY);
    assert(prepare(a, "overflow.dll", "Counter.pex").status == SKYRIM_DLL_LIMIT);
    free(a.data);
    free(b.data);
    free(c.data);
    free(d.data);
    register_functions();
    SkyrimVmScope scope;
    assert(skyrim_vm_scope_current(&scope) && scope.registry == REGISTRY);
    const unsigned start = 1 + !pc_guest_classic_dll_only;
    settings.object = objects[start - 1];
    if (!pc_guest_classic_dll_only) check_builtin();
    else {
        unsigned builtins = 0;
        assert(!skse_skyui_enabled() && skse_native_table(&builtins) && builtins == 1);
    }
    assert(registrations == start + 4 && !strcmp(class_names[start], "Counter"));
    assert(!strcmp(class_names[start + 1], "Mirror") && !strcmp(class_names[start + 2], "Echo"));
    assert(!strcmp(class_names[start + 3], "Invert"));
    const uint32_t thunk = M32(M32(objects[start]) + RUN_SLOT * 4);
    assert(run_values(thunk, settings.object, REGISTRY, RESULT) && M32(RESULT + 4) == settings.result);
    for (unsigned i = start; i < registrations; ++i) {
        assert(!strcmp(function_names[i], "Apply") && M32(M32(objects[i]) + RUN_SLOT * 4) == thunk);
    }
    assert(skyrim_classic_dll_status(first.slot).status == SKYRIM_DLL_LINKED);
    apply(1, 42, true, 42);
    apply(2, 0x40300000, true, 0xc0300000); /* 2.75 -> -2.75 */
    apply(1, (uint32_t)-7, true, 35);
    strcpy(GPTR(FILE_TEXT), "private copy");
    argument(0, 2, FILE_TEXT);
    assert(run_values(thunk, objects[start + 2], REGISTRY, RESULT) && M32(RESULT) == 2);
    assert(is_fixture_string(M32(RESULT + 4)) && !strcmp(GSTR(M32(RESULT + 4)), "private copy"));
    argument(0, 5, 0);
    assert(run_values(thunk, objects[start + 3], REGISTRY, RESULT) && M32(RESULT) == 5 && M32(RESULT + 4) == 1);
    assert(skyrim_classic_dll_status(first.slot).calls == 2);
    assert(skyrim_classic_dll_status(second.slot).calls == 1);
    skyrim_vm_epoch_before_revert(SKYRIM_VM_REVERT_LOAD);
    apply(1, 5, false, 0);
    skyrim_vm_epoch_after_load(1);
    apply(1, 5, true, 5); /* Private DLL globals reset in the new world. */
    /* Total 99 yields a mistyped result. Total 100 calls the deferred import. */
    apply(1, pc_guest_classic_dll_only ? 95 : 94, false, 0);
    stopped = skyrim_classic_dll_status(first.slot);
    assert(stopped.status == SKYRIM_DLL_FAILED && stopped.calls == 3 && stopped.errors);
    if (pc_guest_classic_dll_only) {
        assert(stopped.reason == SKYRIM_DLL_REASON_CALLED_IMPORT && stopped.deferred == 1);
        assert(!strcmp(stopped.missing_symbol, "Sleep"));
    }
    apply(1, 1, false, 0);
    apply(2, 0xc0300000, true, 0x40300000);
    skyrim_classic_dll_retire();
    apply(2, 0x40300000, false, 0);
    assert(run_values(thunk, settings.object, REGISTRY, RESULT) && M32(RESULT + 4) == settings.result);
    return 0;
}
