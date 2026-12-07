/* Exercise an actual _setjmp3 followed by longjmp from a different lifted frame. */
#include "funcs_exe.h"
#include "rt_table.h"
#include <assert.h>
#include <stdlib.h>

enum { DATA = 0x4000, ENV = 0x5000, LONGJMP_IMPORT = 0x6004, STACK = 0x8000 };
static uint8_t memory[1 << 16];
uint8_t *MEM = memory;
extern void rt_longjmp(CPU *, uint32_t, uint32_t) __attribute__((noreturn));

void rt_fatal(const char *format, ...) { (void)format; abort(); }

void rt_call_ic(CPU *c, uint32_t target, const FnEntry **cache) {
    (void)cache;
    assert(target == M32(LONGJMP_IMPORT) && target == 0xf001);
    assert(M32(c->r[4] + 4) == ENV);
    rt_longjmp(c, M32(c->r[4] + 4), M32(c->r[4] + 8));
}

int main(void) {
    const uint32_t returns[] = {0, 1, 9, UINT32_MAX};
    for (unsigned top = 0; top < 8; ++top) {
        for (size_t i = 0; i < sizeof returns / sizeof returns[0]; ++i) {
            CPU cpu = {0};
            memset(memory, 0, sizeof memory);
            cpu.top = top;
            cpu.r[2] = DATA;
            cpu.r[3] = 31;
            cpu.r[4] = STACK;
            cpu.r[5] = 53;
            cpu.r[6] = 67;
            cpu.r[7] = 79;
            double expected[8];
            for (unsigned j = 0; j < 8; ++j) expected[j] = cpu.st[j] = 100.0 + j;
            M32(LONGJMP_IMPORT) = 0xf001;
            expected[(top + 7) & 7] = MF64(DATA) = 1.25 + top;
            expected[(top + 6) & 7] = MF64(DATA + 8) = -2.5 - i;
            expected[(top + 5) & 7] = MF64(DATA + 16) = 4.75 + i;
            M32(DATA + 24) = returns[i];
            TEST_ENTRY(&cpu);
            assert(cpu.r[0] == (returns[i] ? returns[i] : 1) && cpu.r[4] == STACK + 4);
            assert(cpu.r[3] == 31 && cpu.r[5] == 53 && cpu.r[6] == 67 && cpu.r[7] == 79);
            assert(M32(DATA + 60) == 1 && M32(DATA + 56) == 0);
            assert(cpu.top == top && !memcmp(cpu.st, expected, sizeof expected));
            assert(MF64(DATA + 32) == MF64(DATA + 16) && MF64(DATA + 40) == MF64(DATA + 8));
            assert(MF64(DATA + 48) == MF64(DATA));
        }
    }
    return 0;
}
