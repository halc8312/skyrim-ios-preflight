// SPDX-License-Identifier: GPL-3.0-only
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include "util_likely.h"
#include "util_vector.h"

namespace dxvk {
using UINT = unsigned;
using INT = int;
using HRESULT = int;
constexpr HRESULT D3D_OK = 0, D3DERR_INVALIDCALL = -1;
enum DxsoProgramType { VertexShader = 0, PixelShader = 1 };
using DxsoProgramTypes = DxsoProgramType;
enum class D3D9ConstantType { Float, Int, Bool };
constexpr auto F = D3D9ConstantType::Float, I = D3D9ConstantType::Int, B = D3D9ConstantType::Bool;

struct Bank {
    Vector4 fConsts[32];
    Vector4i iConsts[16];
    uint32_t bConsts[1]{};
};
struct D3D9CapturableState { Bank vsConsts, psConsts; };
#include "update.inc"

struct Recorder {
    unsigned calls = 0;
    template<DxsoProgramType, D3D9ConstantType, typename T>
    int SetShaderConstants(UINT, const T*, UINT) { ++calls; return 17; }
};
struct Device {
    struct { bool d3d9FloatEmulation = true; } m_d3d9Options;
    D3D9CapturableState m_state{};
    struct { struct { uint32_t maxConstIndexF = 12, maxConstIndexI = 5; } meta; bool dirty = true; } m_consts[2];
    Recorder recorder;
    Recorder* m_recorder = &recorder;
    bool swvp = false, record = false;
    bool CanSWVP() const { return swvp; }
    bool ShouldRecord() const { return record; }
    template<DxsoProgramType, D3D9ConstantType C> static constexpr unsigned DetermineSoftwareRegCount() {
        return C == F ? 32 : 16;
    }
    template<DxsoProgramType P, D3D9ConstantType C> unsigned DetermineHardwareRegCount() const {
        return C == F && P == VertexShader && !swvp ? 24 : DetermineSoftwareRegCount<P, C>();
    }
    unsigned uploads = 0;
    std::array<Bank, 2> shader{};
    void draw() {
        for (unsigned p = 0; p < 2; ++p) {
            if (!m_consts[p].dirty) continue;
            const Bank& src = p == VertexShader ? m_state.vsConsts : m_state.psConsts;
            const auto& meta = m_consts[p].meta;
            std::copy_n(src.fConsts, meta.maxConstIndexF, shader[p].fConsts);
            std::copy_n(src.iConsts, meta.maxConstIndexI, shader[p].iConsts);
            if (p == VertexShader && swvp) shader[p].bConsts[0] = src.bConsts[0];
            m_consts[p].dirty = false;
            ++uploads;
        }
    }
};
struct Pinned : Device {
#include "pinned.inc"
};
struct Staged : Device {
#include "staged.inc"
};
struct Pair {
    Pinned a;
    Staged b;
    unsigned draws = 0;
    template<DxsoProgramType P, D3D9ConstantType C, typename T>
    void write(unsigned start, const T* data, unsigned count) {
        const int oldResult = a.set<P, C>(start, data, count);
        assert((oldResult == b.set<P, C>(start, data, count)));
    }
    void draw() {
        a.draw(); b.draw(); ++draws;
        assert(std::memcmp(&a.m_state, &b.m_state, sizeof(a.m_state)) == 0);
        assert(std::memcmp(a.shader.data(), b.shader.data(), sizeof(a.shader)) == 0);
        assert(a.recorder.calls == b.recorder.calls);
    }
};
void run(bool swvp, bool floatEmu) {
    Pair p;
    p.a.swvp = p.b.swvp = swvp;
    p.a.m_d3d9Options.d3d9FloatEmulation = p.b.m_d3d9Options.d3d9FloatEmulation = floatEmu;
    p.draw();
    std::array<float, 32> values{};
    std::array<int, 32> ints{};
    p.write<VertexShader, F>(0, values.data(), 4);
    p.write<PixelShader, I>(2, ints.data(), 3);
    p.draw();
    assert(p.a.uploads == 4 && p.b.uploads == 2u + unsigned(swvp));
    // Pending shader changes must survive an identical write.
    p.a.m_consts[PixelShader].dirty = p.b.m_consts[PixelShader].dirty = true;
    p.write<PixelShader, I>(2, ints.data(), 3);
    p.draw();
    assert(p.b.uploads == 3u + unsigned(swvp));
    // Software vertex uploads also carry the bool bank.
    int enabled = 1;
    p.write<VertexShader, B>(3, &enabled, 1);
    p.write<VertexShader, F>(0, values.data(), 4);
    p.draw();
    if (swvp) assert(p.b.shader[VertexShader].bConsts[0] == 8);
    p.a.record = p.b.record = true;
    p.write<VertexShader, F>(0, values.data(), 4);
    p.write<PixelShader, I>(0, ints.data(), 2);
    p.a.record = p.b.record = false;
    p.write<VertexShader, F>(30, values.data(), 4);
    p.write<PixelShader, I>(0, static_cast<const int*>(nullptr), 1);
    p.write<PixelShader, I>(16, static_cast<const int*>(nullptr), 0);
    p.draw();
    assert(p.b.recorder.calls == 2);
    // Crossed active ranges must still update their tail for Get* and later shaders.
    ints[7] = 93;
    p.write<PixelShader, I>(4, ints.data(), 2);
    p.draw();
    assert(p.b.m_state.psConsts.iConsts[5].data[3] == 93);
    p.a.m_consts[PixelShader].meta.maxConstIndexI = p.b.m_consts[PixelShader].meta.maxConstIndexI = 8;
    p.a.m_consts[PixelShader].dirty = p.b.m_consts[PixelShader].dirty = true;
    p.draw();
    assert(p.b.shader[PixelShader].iConsts[5].data[3] == 93);
    // Both signs of zero, NaN payloads, denormals, and infinities.
    const uint32_t bits[] = {0x80000000, 0x7fc10001, 0x7fc10002, 0x00000001, 0xff800000, 0x7f800000, 0, 0xffc00002};
    std::memcpy(values.data(), bits, sizeof(bits));
    p.write<PixelShader, F>(1, values.data(), 2);
    p.draw();
    const unsigned before = p.b.uploads;
    p.write<PixelShader, F>(1, values.data(), 2);
    p.draw();
    assert(p.b.uploads == before + unsigned(floatEmu));
    values[0] = 0.f;
    p.write<PixelShader, F>(1, values.data(), 2);
    p.draw();
    assert(!std::signbit(p.b.shader[PixelShader].fConsts[1].x));
    std::mt19937 rng(20261207);
    for (unsigned i = 0; i < 10000; ++i) {
        const unsigned reg = rng() % 12;
        const unsigned count = 1 + rng() % 4;
        if ((rng() & 3) == 0) {
            uint32_t v = rng(); std::memcpy(&values[rng() % (4*count)], &v, sizeof(v));
            ints[rng() % (4*count)] = static_cast<int>(rng());
        }
        p.write<VertexShader, F>(reg, values.data(), count);
        p.write<PixelShader, I>(reg, ints.data(), count);
        p.draw();
        // Repeat both writes across a draw; sometimes include another writer before the draw.
        p.write<VertexShader, F>(reg, values.data(), count);
        p.write<PixelShader, I>(reg, ints.data(), count);
        if ((i & 3) == 0) p.write<PixelShader, F>(reg, values.data(), count);
        p.draw();
    }
    assert(p.b.uploads < p.a.uploads);
    std::printf("swvp=%d floatEmu=%d draws=%u constant uploads=%u -> %u\n", swvp, floatEmu, p.draws, p.a.uploads, p.b.uploads);
}
}
int main() {
    for (bool swvp : {false, true})
        for (bool emu : {false, true}) dxvk::run(swvp, emu);
}
