// SPDX-License-Identifier: GPL-3.0-only
// The four methods included below are taken from the pinned and staged DXVK.
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>
#include "util_bit.h"

namespace caps { constexpr unsigned MaxStreams = 16; }
namespace bit = dxvk::bit;
constexpr unsigned D3DPOOL_DEFAULT = 0;

struct Buffer {
    struct Descriptor { unsigned Pool = 0; } desc;
    unsigned id = 0;
    bool dirty = false;
    Buffer* GetCommonBuffer() { return this; }
    const Descriptor* Desc() const { return &desc; }
    bool NeedsUpload() const { return desc.Pool != D3DPOOL_DEFAULT && dirty; }
};

struct Device {
    struct Binding { Buffer* vertexBuffer = nullptr; unsigned offset = 0, stride = 0; };
    struct { std::array<Binding, caps::MaxStreams> vertexBuffers{}; } m_state;
    std::array<Buffer, 8> buffers{};
    std::vector<unsigned> uploads, binds;
    unsigned probes = 0;

    Device() {
        for (unsigned i = 0; i < buffers.size(); ++i) {
            buffers[i].id = i;
            buffers[i].desc.Pool = i % 4;
        }
    }
    Buffer* GetCommonBuffer(Buffer* b) { ++probes; return b; }
    void FlushBuffer(Buffer* b) { uploads.push_back(b->id); b->dirty = false; }
    void BindVertexBuffer(unsigned i, Buffer*, unsigned, unsigned) { binds.push_back(i); }
};
struct Reference : Device {
#include "reference.inc"
};
struct Candidate : Device {
    uint32_t m_uploadEligibleStreams = 0;
#include "candidate.inc"
};

int main() {
    Reference a;
    Candidate b;
    auto bind = [&](unsigned slot, unsigned id, unsigned offset, unsigned stride) {
        a.set(slot, id < 8 ? &a.buffers[id] : nullptr, offset, stride);
        b.set(slot, id < 8 ? &b.buffers[id] : nullptr, offset, stride);
    };
    auto compare = [&]() {
        a.draw();
        b.draw();
        assert(a.uploads == b.uploads && a.binds == b.binds);
        for (unsigned i = 0; i < a.buffers.size(); ++i)
            assert(a.buffers[i].dirty == b.buffers[i].dirty);
        for (unsigned i = 0; i < caps::MaxStreams; ++i) {
            const auto& x = a.m_state.vertexBuffers[i];
            const auto& y = b.m_state.vertexBuffers[i];
            assert((x.vertexBuffer ? x.vertexBuffer->id : 8) == (y.vertexBuffer ? y.vertexBuffer->id : 8));
            assert(x.offset == y.offset && x.stride == y.stride);
        }
        a.uploads.clear(); b.uploads.clear();
        a.binds.clear(); b.binds.clear();
    };
    bind(0, 0, 0, 32); // default pool only
    compare();
    assert(a.probes == 16 && b.probes == 0);
    bind(0, 1, 0, 20);
    bind(15, 1, 8, 36); // two streams alias one mutable managed buffer
    a.buffers[1].dirty = b.buffers[1].dirty = true;
    compare();
    assert(a.probes == 32 && b.probes == 2);
    a.up(); b.up();     // stream 15 still needs checks after UP unbinds stream 0
    a.buffers[1].dirty = b.buffers[1].dirty = true;
    compare();
    assert(a.probes == 48 && b.probes == 3);
    for (unsigned slot = 0; slot < caps::MaxStreams; ++slot)
        bind(slot, 1 + slot % 3, 0, 16);
    for (unsigned id = 1; id <= 3; ++id)
        a.buffers[id].dirty = b.buffers[id].dirty = true;
    compare();
    assert(a.probes == 64 && b.probes == 19);
    for (unsigned slot = 0; slot < 15; ++slot) bind(slot, 8, 0, 0);
    bind(15, 1, 8, 36);
    std::mt19937 rng(9231);
    for (unsigned i = 0; i < 50000; ++i) {
        switch (rng() % 5) {
            case 0: {
                unsigned slot = rng() % 16;
                unsigned id = rng() % 9;
                unsigned offset = rng() % 20;
                unsigned stride = rng() % 80;
                bind(slot, id, offset, stride);
                break;
            }
            case 1: { unsigned id = rng() % 8; a.buffers[id].dirty = b.buffers[id].dirty = true; break; }
            case 2: a.up(); b.up(); break;
            case 3: a.indexedUp(); b.indexedUp(); break;
            default: break;
        }
        compare();
    }
    std::printf("50004 draw preparations matched, stream checks %u -> %u\n", a.probes, b.probes);
}
