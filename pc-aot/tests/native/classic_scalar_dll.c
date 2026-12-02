/* SPDX-License-Identifier: GPL-3.0-only
 * Test plugins sharing the Classic i386 registration and Run ABI. */
#define BUILD_FIXTURE
#include "../../experiments/skse-plugin-vm/test_fixture.h"

typedef struct { uint32_t type, bits; } Value;
typedef uint32_t *(__thiscall *Allocate)(void *, unsigned, unsigned, unsigned);
typedef uint32_t *(__thiscall *Construct)(uint32_t *, const char *, const char *, unsigned, unsigned);
typedef void (__thiscall *Register)(void *, uint32_t *);
typedef const Value *(__thiscall *Get)(uint32_t, const uint32_t *, unsigned, unsigned);

static const Value *arg(const uint32_t *state, unsigned index) {
    return ((Get)0xc3ac40)(state[0], state, index, 0);
}

#ifdef FIXTURE_COUNTER
__declspec(dllimport) void __stdcall Sleep(uint32_t milliseconds);
__declspec(dllimport) void *__stdcall GetModuleHandleA(const char *);
__declspec(dllimport) void *__stdcall GetProcAddress(void *, const char *);
static const char script[] = "Counter";
enum { result_type = 3, argc = 1 };
static const unsigned types[] = {3};
static uint32_t total;
static void compute(Value *out, const uint32_t *state) {
    total += arg(state, 0)->bits;
    if (total == 100) Sleep(1);
    /* Intentionally violate the return signature to test failure isolation. */
    if (total == 99) out->type = 4;
    out->bits = total;
}
#elif defined(FIXTURE_VOID)
static const char script[] = "Accumulate";
enum { result_type = 0, argc = 1 };
static const unsigned types[] = {3};
static uint32_t total;
static void compute(Value *out, const uint32_t *state) {
    typedef void (__thiscall *Destroy)(Value *);
    total += arg(state, 0)->bits;
    ((Destroy)0xc328e0)(out);
    out->type = 0;
    out->bits = total == 99; /* Malformed None. */
}
#elif defined(FIXTURE_ECHO)
static const char script[] = "Echo";
enum { result_type = 2, argc = 1 };
static const unsigned types[] = {2};
static void compute(Value *out, const uint32_t *state) {
    typedef void (__thiscall *SetString)(uint32_t *, uint32_t);
    ((SetString)0xa51210)(&out->bits, arg(state, 0)->bits);
}
#elif defined(FIXTURE_INVERT)
static const char script[] = "Invert";
enum { result_type = 5, argc = 1 };
static const unsigned types[] = {5};
static void compute(Value *out, const uint32_t *state) {
    out->bits = !arg(state, 0)->bits;
}
#else
static const char script[] = "Mirror";
enum { result_type = 4, argc = 2 };
static const unsigned types[] = {4, 5};
static void compute(Value *out, const uint32_t *state) {
    uint32_t bits = arg(state, 0)->bits;
    out->bits = arg(state, 1)->bits ? bits ^ UINT32_C(0x80000000) : bits;
}
#endif

static _Bool __thiscall run(uint32_t *self, void *base, void *registry, uint32_t stack,
                             Value *out, const uint32_t *state) {
    (void)stack;
    if (base || !registry || state[7] != argc) return 0;
    out->type = self[5];
    ((void (*)(Value *, const uint32_t *))self[11])(out, state);
#ifdef FIXTURE_VOID
    if (total == 98) return 0; /* Valid None cannot compensate for a failed Run. */
#endif
    return 1;
}

static const uintptr_t vtable[23] = {[22] = (uintptr_t)run};

static _Bool __cdecl bind(void *registry) {
    uint32_t *obj = ((Allocate)0xa48d60)((void *)0x1b418b0, 0x30, 0, 0);
    if (!obj || ((Construct)0xc46c00)(obj, "Apply", script, 1, argc) != obj) return 0;
    obj[0] = (uintptr_t)vtable;
    obj[5] = result_type;
    obj[11] = (uintptr_t)compute;
    for (unsigned i = 0; i < argc; ++i) ((uint32_t *)obj[6])[2 * i + 1] = types[i];
    ((Register)(*(uintptr_t **)registry)[0x17])(registry, obj);
    return 1;
}

_Bool __cdecl SKSEPlugin_Query(const FixtureInterface *api, FixtureInfo *info) {
    info->info_version = 1;
    info->name = script;
    info->plugin_version = 1;
    return !api->is_editor && api->runtime_version == 0x09200000 && api->skse_version == 0x01070030;
}

_Bool __cdecl SKSEPlugin_Load(const FixtureInterface *api) {
#ifdef FIXTURE_COUNTER
    void *kernel = GetModuleHandleA("kernel32.dll");
    if (!kernel || !GetProcAddress(kernel, "GetLastError") || GetProcAddress(kernel, "Sleep")) return 0;
#endif
#ifdef FIXTURE_SLEEP_LOAD
    Sleep(1);
#endif
    const FixturePapyrus *papyrus = api->query_interface(2);
    return papyrus && papyrus->version == 1 && papyrus->register_callback(bind);
}
