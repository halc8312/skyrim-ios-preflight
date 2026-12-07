/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef SKSE_NATIVE_SSE_REFERENCE
#include <xmmintrin.h>
#if defined(_WIN32) && !defined(_M_IX86)
#error The native Windows reference must be a 32-bit x86 process.
#endif
#else
#include "x86_call.h"
#endif

typedef enum { WIDEN, NARROW, NARROW_PAIR, WIDEN_PAIR, ADD_SINGLE, INT_TO_DOUBLE } SseOp;

static const char *const mnemonics[] = {"CVTSS2SD", "CVTSD2SS", "CVTPD2PS", "CVTPS2PD", "ADDSS", "CVTSI2SD"};
static const uint32_t initial[] = {0x00112233, 0x44556677, 0x8899aabb, 0xccddeeff};

static const uint32_t singles[] = {
    0x3f800000, 0xbfc00000, 0x00000000, 0x80000000,
    0x00000001, 0x807fffff, 0x00800000, 0x7f7fffff,
    0x7f800000, 0xff800000,
    0x7fc12345, 0xffc12345, 0x7f801234, 0xff800001,
};

static const uint64_t doubles[] = {
    UINT64_C(0x3ff0000000000000), UINT64_C(0xbff8000000000000),
    UINT64_C(0x0000000000000000), UINT64_C(0x8000000000000000),
    UINT64_C(0x0000000000000001), UINT64_C(0x800fffffffffffff), // binary64 subnormals
    UINT64_C(0x3690000000000000), UINT64_C(0x3690000000000001), // tie and just above half of one binary32 subnormal
    UINT64_C(0xb690000000000000), UINT64_C(0x36a0000000000000), // negative zero tie and smallest binary32 subnormal
    UINT64_C(0x380fffffe0000000), UINT64_C(0x3810000000000000), // rounding into smallest binary32 normal
    UINT64_C(0x3ff000000fffffff), UINT64_C(0x3ff0000010000000), // just below tie and tie with an even lower result
    UINT64_C(0x3ff0000010000001), UINT64_C(0x3ff0000030000000), // just above tie and tie with an even upper result
    UINT64_C(0xbff0000030000000), UINT64_C(0x47efffffe0000000), // negative tie and largest finite binary32
    UINT64_C(0x47effffff0000000), UINT64_C(0x7ff0000000000000), // ties to infinity and input infinity
    UINT64_C(0xfff0000000000000), UINT64_C(0x7ff8123456789abc), // negative infinity and quiet NaN
    UINT64_C(0xfff923456789abcd), UINT64_C(0x7ff0000000000001), // negative quiet NaN and tiny signaling payload
    UINT64_C(0xfff0123456789abc), UINT64_C(0x7ff0000100000000), // signed signaling payloads
    UINT64_C(0x0010000000000000), UINT64_C(0x8010000000000000), // smallest normal binary64
    UINT64_C(0x7fefffffffffffff), UINT64_C(0xffefffffffffffff), // largest finite binary64 magnitudes
};

#ifdef SKSE_NATIVE_SSE_REFERENCE
static void convert(SseOp operation, bool memory, const uint64_t input[2], uint8_t output[16]) {
    uint32_t before[4];
    memcpy(before, initial, sizeof before);
    if (operation == ADD_SINGLE) before[0] = (uint32_t)input[1];
    /* Default MXCSR masks exceptions and disables DAZ/FTZ, with round-to-nearest-even. */
    unsigned old = _mm_getcsr();
    _mm_setcsr(0x1f80);
#define RUN_SSE(op, preload, source) \
    __asm__ volatile("movdqu (%[initial]), %%xmm0\n\t" preload \
                     #op " " source ", %%xmm0\n\t" "movdqu %%xmm0, (%[output])" \
                     : : [initial] "r"(before), [input] "r"(input), [output] "r"(output) \
                     : "xmm0", "xmm1", "ecx", "memory")
#define CONVERT_MODE(op) do { \
    if (memory) RUN_SSE(op, "", "(%[input])"); \
    else RUN_SSE(op, "movdqu (%[input]), %%xmm1\n\t", "%%xmm1"); \
} while (0)
    switch (operation) {
    case WIDEN: CONVERT_MODE(cvtss2sd); break;
    case NARROW: CONVERT_MODE(cvtsd2ss); break;
    case NARROW_PAIR: CONVERT_MODE(cvtpd2ps); break;
    case WIDEN_PAIR: CONVERT_MODE(cvtps2pd); break;
    case ADD_SINGLE: CONVERT_MODE(addss); break;
    case INT_TO_DOUBLE:
        if (memory) RUN_SSE(cvtsi2sdl, "", "(%[input])");
        else RUN_SSE(cvtsi2sdl, "movl (%[input]), %%ecx\n\t", "%%ecx");
        break;
    }
#undef CONVERT_MODE
#undef RUN_SSE
    _mm_setcsr(old);
}
#else
static uint8_t scratch[256];
enum { IMAGE = 0x00100000, SCRATCH = 0x00200000, DATA_OFFSET = 0x80, OUTPUT_OFFSET = 32 };

static void instruction(uint8_t *bytes, size_t *used, uint8_t prefix, uint8_t opcode,
                        uint8_t operand, uint32_t address) {
    if (prefix) bytes[(*used)++] = prefix;
    bytes[(*used)++] = 0x0f;
    bytes[(*used)++] = opcode;
    bytes[(*used)++] = operand;
    if ((operand & 0xc7) == 0x05) { // mod=0, r/m=5 is a 32-bit absolute address.
        for (unsigned i = 0; i < 4; ++i) bytes[(*used)++] = (uint8_t)(address >> (8 * i));
    }
}

static SkseX86Result interpreted(SseOp operation, bool memory, const uint64_t input[2], bool truncated) {
    static const uint8_t prefixes[] = {0xf3, 0xf2, 0x66, 0, 0xf3, 0xf2};
    static const uint8_t opcodes[] = {0x5a, 0x5a, 0x5a, 0x5a, 0x58, 0x2a};
    static const uint32_t widths[] = {4, 8, 16, 8, 4, 4};
    uint8_t image_bytes[DATA_OFFSET + 16] = {0};
    size_t used = 0;
    instruction(image_bytes, &used, 0xf3, 0x6f, 0x05, SCRATCH); // MOVDQU xmm0, [initial]
    const unsigned source = operation == WIDEN_PAIR ? 0 : 1; // CVTPS2PD xmm0, xmm0 aliases both input lanes.
    if (operation == INT_TO_DOUBLE) {
        const uint8_t set_flags[] = {0x68, 0xd5, 0x08, 0, 0, 0x9d};
        memcpy(image_bytes + used, set_flags, sizeof set_flags);
        used += sizeof set_flags;
        if (!memory) {
            image_bytes[used++] = 0xb9; // MOV ecx, imm32
            for (unsigned i = 0; i < 4; ++i) image_bytes[used++] = (uint8_t)(input[0] >> (8 * i));
        }
    } else if (!memory) {
        instruction(image_bytes, &used, 0xf3, 0x6f, 0x05 + 8 * source, SCRATCH + 16);
    }
    instruction(image_bytes, &used, prefixes[operation], opcodes[operation],
                memory ? 0x05 : 0xc0 + source, IMAGE + DATA_OFFSET);
    instruction(image_bytes, &used, 0xf3, 0x7f, 0x05, SCRATCH + OUTPUT_OFFSET); // MOVDQU [output], xmm0
    if (operation == INT_TO_DOUBLE) {
        image_bytes[used++] = 0x9c; // PUSHFD
        image_bytes[used++] = 0x58; // POP eax
    }
    image_bytes[used++] = 0xc3; // RET

    memset(scratch, 0, sizeof scratch);
    memcpy(scratch, initial, sizeof initial);
    if (operation == ADD_SINGLE) memcpy(scratch, &input[1], 4);
    memcpy(scratch + 16, input, 16);
    memset(scratch + OUTPUT_OFFSET, 0xa5, 16);
    memcpy(image_bytes + DATA_OFFSET, input, sizeof image_bytes - DATA_OFFSET);
    uint32_t readable = widths[operation] - (truncated ? 1 : 0);
    SksePeImage image = {
        .base = IMAGE, .size = memory ? DATA_OFFSET + readable : (uint32_t)used, .bytes = image_bytes,
        .section_count = memory ? 2 : 1,
        .sections = {{0, (uint32_t)used, SKSE_PE_READ | SKSE_PE_EXEC}, {DATA_OFFSET, readable, SKSE_PE_READ}},
    };
    return skse_x86_call(&image, IMAGE, (SkseX86Scratch){SCRATCH, scratch, sizeof scratch}, NULL, 0, 30,
                         (SkseX86Services){0}, SKSE_X86_CDECL);
}

static void convert(SseOp operation, bool memory, const uint64_t input[2], uint8_t output[16]) {
    SkseX86Result result = interpreted(operation, memory, input, false);
    if (result.status != SKSE_X86_OK) {
        fprintf(stderr, "%s %s inputs %016" PRIx64 " %016" PRIx64 ": status %u at %08" PRIx32 "\n",
                mnemonics[operation], memory ? "mem" : "reg", input[0], input[1],
                (unsigned)result.status, result.fault_address);
    }
    assert(result.status == SKSE_X86_OK);
    if (operation == INT_TO_DOUBLE) assert((result.eax & 0x8d5u) == 0x8d5u);
    memcpy(output, scratch + OUTPUT_OFFSET, 16);
}

static void check_comiss(void) {
    uint8_t bytes[] = {
        0xf3, 0x0f, 0x10, 0x44, 0x24, 0x04, // MOVSS xmm0, [esp+4]
        0x68, 0xd5, 0x0c, 0, 0, 0x9d,       // set all six arithmetic flags and DF
        0xb8, 0x12, 0x34, 0x56, 0x78,       // MOV eax, 0x78563412
        0x9f, 0xa3, 0x00, 0x00, 0x20, 0x00, // LAHF, MOV [scratch], eax
        0x0f, 0x2f, 0x44, 0x24, 0x08,       // [U]COMISS xmm0, [esp+8]
        0x9f, 0xa3, 0x04, 0x00, 0x20, 0x00, // LAHF, MOV [scratch+4], eax
        0x9c, 0x58, 0xfc, 0xc3               // PUSHFD, POP eax, CLD, RET
    };
    SksePeImage image = {.base = IMAGE, .size = sizeof bytes, .bytes = bytes, .section_count = 1,
                         .sections = {{0, sizeof bytes, SKSE_PE_READ | SKSE_PE_EXEC}}};
    const uint32_t cases[][3] = {
        {0, 0x80000000, 0x40}, {1, 0, 0}, {0x80000001, 0, 1}, {0xbf800000, 0xc0000000, 0},
        {0xff800000, 0x7f800000, 1}, {0x7f800000, 0x7f800000, 0x40},
        {0, 0x7fc00000, 0x45}, {0xff800001, 0, 0x45}
    };
    for (unsigned op = 0x2e; op <= 0x2f; ++op) {
        bytes[24] = (uint8_t)op;
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            SkseX86Result result = skse_x86_call(&image, IMAGE, (SkseX86Scratch){SCRATCH, scratch, sizeof scratch},
                                                cases[i], 2, 30, (SkseX86Services){0}, SKSE_X86_CDECL);
            assert(result.status == SKSE_X86_OK && (result.eax & 0xcd5) == (0x400 | cases[i][2]));
            uint32_t flags[2];
            memcpy(flags, scratch, sizeof flags);
            assert(flags[0] == 0x7856d712 && flags[1] == (0x78560212 | cases[i][2] << 8));
        }
    }
}

static void check_mulss(void) {
    uint8_t bytes[] = {
        0xf3, 0x0f, 0x10, 0x44, 0x24, 0x04, // MOVSS xmm0, [esp+4]
        0xf3, 0x0f, 0x59, 0x44, 0x24, 0x08, // MULSS xmm0, [esp+8]
        0x66, 0x0f, 0x7e, 0xc0, 0xc3         // MOVD eax, xmm0; RET
    };
    SksePeImage image = {.base = IMAGE, .size = sizeof bytes, .bytes = bytes, .section_count = 1,
                         .sections = {{0, sizeof bytes, SKSE_PE_READ | SKSE_PE_EXEC}}};
    const uint32_t cases[][3] = {
        {0, 0xbf800000, 0x80000000}, {1, 0xbf800000, 0x80000001}, {0x40000000, 0x7f7fffff, 0x7f800000},
        {0xbfc00000, 0x3fc00000, 0xc0100000}, {0x3f800001, 0x3fc00000, 0x3fc00002},
        {1, 0x3f000000, 0}, {3, 0x3f000000, 2}, {0x00800000, 0x3f000000, 0x00400000},
        {0x7f800000, 0, 0}, {0x7fc00000, 0x3f800000, 0}
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        SkseX86Result result = skse_x86_call(&image, IMAGE, (SkseX86Scratch){SCRATCH, scratch, sizeof scratch},
                                            cases[i], 2, 30, (SkseX86Services){0}, SKSE_X86_CDECL);
        if ((cases[i][0] & 0x7f800000u) == 0x7f800000u)
            assert(result.status == SKSE_X86_UNSUPPORTED_INSTRUCTION);
        else assert(result.status == SKSE_X86_OK && result.eax == cases[i][2]);
    }
}

static void check_boundaries(void) {
    check_comiss();
    check_mulss();
    const uint64_t input[] = {UINT64_C(0x3ff0000030000000), UINT64_C(0xb690000000000000)};
    for (SseOp operation = WIDEN; operation <= INT_TO_DOUBLE; ++operation) {
        SkseX86Result result = interpreted(operation, true, input, true);
        assert(result.status == SKSE_X86_MEMORY_FAULT && result.fault_address == IMAGE + DATA_OFFSET);
        for (unsigned i = 0; i < 16; ++i) assert(scratch[OUTPUT_OFFSET + i] == 0xa5);
    }
    // Check exact canonical values even on hosts without native SSE2.
    uint8_t out[16];
    uint32_t lanes[4];
    const uint64_t minimum[] = {1, 0}; // Smallest binary32 subnormal.
    convert(WIDEN, true, minimum, out);
    memcpy(lanes, out, sizeof lanes);
    assert(lanes[0] == 0 && lanes[1] == 0x36a00000);
    convert(NARROW, true, input, out);
    memcpy(lanes, out, sizeof lanes);
    assert(lanes[0] == 0x3f800002);
    convert(NARROW_PAIR, true, input, out);
    memcpy(lanes, out, sizeof lanes);
    assert(lanes[0] == 0x3f800002 && lanes[1] == 0x80000000 && lanes[2] == 0 && lanes[3] == 0);
    const uint64_t pair[] = {UINT64_C(0x800000003f800000), 0};
    convert(WIDEN_PAIR, false, pair, out);
    memcpy(lanes, out, sizeof lanes);
    assert(lanes[0] == 0 && lanes[1] == 0x3ff00000 && lanes[2] == 0 && lanes[3] == 0x80000000);
    const uint64_t unsupported[][2] = {{0x7f800000, 0}, {0, 0xffc00000}};
    for (size_t i = 0; i < sizeof unsupported / sizeof unsupported[0]; ++i)
        assert(interpreted(ADD_SINGLE, false, unsupported[i], false).status == SKSE_X86_UNSUPPORTED_INSTRUCTION);
}
#endif

static void sample(SseOp operation, const uint64_t input[2]) {
    static const uint8_t packed_upper[8] = {0};
    for (unsigned memory = 0; memory <= 1; ++memory) {
        uint8_t out[16];
        convert(operation, memory, input, out);
        if (operation == NARROW_PAIR) assert(!memcmp(out + 8, packed_upper, sizeof packed_upper));
        else if (operation != WIDEN_PAIR) {
            unsigned converted = operation == WIDEN || operation == INT_TO_DOUBLE ? 2 : 1;
            assert(!memcmp(out + converted * 4, initial + converted, (4 - converted) * 4));
        }
        uint32_t lanes[4];
        memcpy(lanes, out, sizeof lanes);
        printf("%s %s %016" PRIx64 " %016" PRIx64 " -> %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 "\n",
               mnemonics[operation], memory ? "mem" : "reg", input[0], input[1], lanes[0], lanes[1], lanes[2], lanes[3]);
    }
}

static void check_addss(void) {
    const uint32_t cases[][3] = {
        {0x80000000, 0x80000000, 0x80000000}, {0, 0x80000000, 0}, {0x3f800000, 0xbf800000, 0},
        {0x00800000, 0x807fffff, 1}, {1, 0x007fffff, 0x00800000},
        {0x3f800000, 0x33800000, 0x3f800000}, {0x3f800001, 0x33800000, 0x3f800002}, // ties to even
        {0x3f800000, 0xb3000000, 0x3f800000}, {0x3f800000, 0xb3000001, 0x3f7fffff}, // spacing below 1
        {0x3f800000, 0xb2ffffff, 0x3f800000}, {0x7f7fffff, 0x7f7fffff, 0x7f800000},
        {0xff7fffff, 0xff7fffff, 0xff800000}
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        const uint64_t pair[] = {cases[i][0], cases[i][1]};
        uint32_t out[4];
        convert(ADD_SINGLE, true, pair, (uint8_t *)out);
        assert(out[0] == cases[i][2]);
        sample(ADD_SINGLE, pair);
    }
    uint32_t seed = 0x719e450b;
    for (unsigned i = 0; i < 1024; ++i) {
        uint64_t pair[2];
        for (unsigned j = 0; j < 2; ++j) {
            seed = seed * 1664525u + 1013904223u;
            pair[j] = (seed & 0x7f800000u) == 0x7f800000u ? seed ^ 0x00800000u : seed;
        }
        sample(ADD_SINGLE, pair);
    }
}

/* Compare the six arithmetic flags to a native x86 CPU using default
 * masked exceptions. Upper XMM lanes carry unrelated data. */
static uint32_t compare_double(uint64_t left, uint64_t right, bool memory) {
#ifdef SKSE_NATIVE_SSE_REFERENCE
    const unsigned old = _mm_getcsr();
    _mm_setcsr(0x1f80);
    uint32_t flags;
#define UCOMISD_FLAGS(preload, source) \
    __asm__ volatile("movsd %[lhs], %%xmm0\n\t" preload \
        "movl $0x7fffffff, %%eax\n\taddl $1, %%eax\n\tmovb $0xd5, %%ah\n\tsahf\n\t" \
        "ucomisd " source ", %%xmm0\n\tlahf\n\tseto %%al" \
        : "=&a"(flags) : [lhs] "m"(left), [rhs] "m"(right) : "xmm0", "xmm1", "cc")
    if (memory) UCOMISD_FLAGS("", "%[rhs]");
    else UCOMISD_FLAGS("movsd %[rhs], %%xmm1\n\t", "%%xmm1");
#undef UCOMISD_FLAGS
    _mm_setcsr(old);
    return ((flags >> 8) & 0xd5u) | ((flags & 1u) << 11);
#else
    uint8_t bytes[DATA_OFFSET + 8] = {0};
    size_t used = 0;
    instruction(bytes, &used, 0xf3, 0x6f, 0x05, SCRATCH);      // MOVDQU xmm0, [lhs]
    instruction(bytes, &used, 0xf3, 0x6f, 0x0d, SCRATCH + 16); // MOVDQU xmm1, [rhs]
    const uint8_t set_flags[] = {0x68, 0xd5, 0x08, 0, 0, 0x9d}; // Set all arithmetic flags.
    memcpy(bytes + used, set_flags, sizeof set_flags);
    used += sizeof set_flags;
    instruction(bytes, &used, 0x66, 0x2e, memory ? 0x05 : 0xc1, IMAGE + DATA_OFFSET);
    bytes[used++] = 0x9c; // PUSHFD
    bytes[used++] = 0x58; // POP eax
    bytes[used++] = 0xc3;
    memset(scratch, 0x5a, sizeof scratch);
    memcpy(scratch, &left, 8);
    memcpy(scratch + 16, &right, 8);
    memcpy(bytes + DATA_OFFSET, &right, 8);
    SksePeImage image = {.base = IMAGE, .size = sizeof bytes, .bytes = bytes, .section_count = 2,
                         .sections = {{0, (uint32_t)used, SKSE_PE_READ | SKSE_PE_EXEC}, {DATA_OFFSET, 8, SKSE_PE_READ}}};
    SkseX86Result result = skse_x86_call(&image, IMAGE, (SkseX86Scratch){SCRATCH, scratch, sizeof scratch},
                                         NULL, 0, 30, (SkseX86Services){0}, SKSE_X86_CDECL);
    assert(result.status == SKSE_X86_OK);
    if (memory && !left && !right) {
        image.sections[1].length = 7;
        SkseX86Result truncated = skse_x86_call(&image, IMAGE, (SkseX86Scratch){SCRATCH, scratch, sizeof scratch},
                                                NULL, 0, 30, (SkseX86Services){0}, SKSE_X86_CDECL);
        assert(truncated.status == SKSE_X86_MEMORY_FAULT && truncated.fault_address == IMAGE + DATA_OFFSET);
    }
    return result.eax & 0x8d5;
#endif
}

int main(void) {
#ifndef SKSE_NATIVE_SSE_REFERENCE
    check_boundaries();
#endif
    check_addss();
    /* All signed powers of two and their neighbors, including both signed limits. */
    for (unsigned bit = 0; bit < 32; ++bit) {
        uint32_t magnitude = UINT32_C(1) << bit;
        for (unsigned sign = 0; sign <= 1; ++sign) {
            uint32_t base = sign ? 0u - magnitude : magnitude;
            for (int offset = -1; offset <= 1; ++offset) {
                const uint64_t input[2] = {base + (uint32_t)offset, 0};
                sample(INT_TO_DOUBLE, input);
            }
        }
    }
    const size_t single_count = sizeof singles / sizeof singles[0];
    for (size_t i = 0; i < single_count; ++i) {
        _Alignas(16) const uint64_t input[2] = {
            (uint64_t)singles[single_count - i - 1] << 32 | singles[i], UINT64_C(0x0123456789abcdef)
        };
        sample(WIDEN, input);
        sample(WIDEN_PAIR, input);
    }
    size_t count = sizeof doubles / sizeof doubles[0];
    for (size_t i = 0; i < count; ++i) {
        for (size_t j = 0; j < count; ++j) {
            printf("UCOMISD %zu %zu reg=%03x mem=%03x\n", i, j,
                   compare_double(doubles[i], doubles[j], false), compare_double(doubles[i], doubles[j], true));
        }
    }
    for (size_t i = 0; i < count; ++i) {
        _Alignas(16) const uint64_t input[2] = {doubles[i], doubles[count - i - 1]};
        sample(NARROW, input);
        sample(NARROW_PAIR, input);
    }
    return 0;
}
