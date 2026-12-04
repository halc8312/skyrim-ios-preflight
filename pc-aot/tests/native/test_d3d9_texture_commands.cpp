// SPDX-License-Identifier: GPL-3.0-only
// Compare deferred execution of the pinned and staged texture bind methods.
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <vector>
#include "util_bit.h"
#include "util_flags.h"
#include "util_likely.h"
#include "rc/util_rc.h"
#include "rc/util_rc_ptr.h"

using DWORD = uint32_t;
namespace bit = dxvk::bit;
constexpr unsigned D3DSAMP_SRGBTEXTURE = 0;
enum class DxsoBindingType { Image };
constexpr uint32_t slotCount = 21;
constexpr uint32_t valid = (1u << slotCount) - 1;
auto RemapStateSamplerShader(uint32_t i) { return std::make_pair(i / 16, i % 16); }
uint32_t computeResourceSlotId(uint32_t stage, DxsoBindingType, uint32_t i) { return stage * 32 + i; }
struct View : dxvk::RcObject {
    explicit View(int id) : id(id) {}
    int id;
};
struct D3D9CommonTexture {
    std::array<dxvk::Rc<View>, 2> views;
    const auto& GetSampleView(bool srgb) const { return views[srgb]; }
};
struct DxvkContext {
    std::vector<std::pair<uint32_t, int>> events;
    void bindResourceView(uint32_t slot, const dxvk::Rc<View>& view, std::nullptr_t) {
        events.emplace_back(slot, view != nullptr ? view->id : 0);
    }
};
namespace dxvk {
    using ::DxvkContext;
    #include "command_chunk.inc"
}
struct Device {
    struct {
        std::array<D3D9CommonTexture, slotCount> textures{};
        std::array<std::array<uint32_t, 1>, slotCount> samplerStates{};
    } m_state;
    uint32_t m_activeTextures = 0, m_dirtyTextures = 0;
    std::vector<std::unique_ptr<dxvk::DxvkCsChunk>> queue;
    unsigned commands = 0, rollovers = 0;
    D3D9CommonTexture* GetCommonTexture(D3D9CommonTexture& texture) { return &texture; }
    template<typename Cmd> void EmitCs(Cmd&& cmd) {
        ++commands;
        if (!queue.empty() && queue.back()->push(cmd)) return;
        if (!queue.empty()) ++rollovers;
        queue.emplace_back(std::make_unique<dxvk::DxvkCsChunk>());
        queue.back()->init(dxvk::DxvkCsChunkFlag::SingleUse);
        assert(queue.back()->push(cmd));
    }
    void execute(DxvkContext& ctx) {
        for (auto& c : queue) c->executeAll(&ctx);
        queue.clear();
    }
};
struct Pinned : Device {
#include "reference.inc"
};
struct Staged : Device {
#include "candidate.inc"
};
int main() {
    Pinned a;
    Staged b;
    std::mt19937 rng(92531);
    unsigned oldCommands = 0, newCommands = 0;
    std::vector<std::pair<uint32_t, int>> expected;
    for (unsigned round = 0; round < 2048; ++round) {
        uint32_t active = rng() & valid, used = rng() & valid;
        if (round == 0) active = used = 0;
        if (round == 1) active = used = 1;
        if (round == 2) active = used = valid;
        if (round == 3) { active = 0; used = valid; }
        // Two adjacent update groups, delimited by a separate draw/query marker.
        for (unsigned group = 0; group < 2; ++group) {
            for (unsigned i = 0; i < slotCount; ++i) {
                const uint32_t state = rng();
                a.m_state.samplerStates[i][0] = b.m_state.samplerStates[i][0] = state;
                for (unsigned gamma = 0; gamma < 2; ++gamma) {
                    int id = 1000 * (group + 1) + i * 2 + gamma;
                    a.m_state.textures[i].views[gamma] = new View(id);
                    b.m_state.textures[i].views[gamma] = new View(id);
                }
            }
            a.m_activeTextures = b.m_activeTextures = active;
            a.m_dirtyTextures = b.m_dirtyTextures = valid;
            a.UndirtyTextures(used);
            b.UndirtyTextures(used);
            assert(a.m_dirtyTextures == (valid & ~used) && b.m_dirtyTextures == a.m_dirtyTextures);
            for (uint32_t i : bit::BitMask(active & used)) {
                auto port = RemapStateSamplerShader(i);
                expected.emplace_back(computeResourceSlotId(port.first, DxsoBindingType::Image, port.second),
                                      a.m_state.textures[i].views[a.m_state.samplerStates[i][0] & 1]->id);
            }
            for (uint32_t i : bit::BitMask(~active & used)) {
                auto port = RemapStateSamplerShader(i);
                expected.emplace_back(computeResourceSlotId(port.first, DxsoBindingType::Image, port.second), 0);
            }
            const unsigned count = bit::popcnt(active & used);
            const unsigned clears = (used & ~active) != 0;
            oldCommands += count + clears;
            newCommands += (count + 1) / 2 + clears;
            auto marker = [](DxvkContext* ctx) { ctx->events.emplace_back(99, -1); };
            expected.emplace_back(99, -1);
            a.EmitCs(marker); b.EmitCs(marker);
            active ^= valid;
            used = rng() & valid;
        }
        // Drop the game-facing views before replaying, as can happen on the CS thread.
        a.m_state.textures = {}; b.m_state.textures = {};
        assert(a.commands == oldCommands + 2 * (round + 1));
        assert(b.commands == newCommands + 2 * (round + 1));
        if (round % 128 == 127) {
            DxvkContext x, y;
            a.execute(x); b.execute(y);
            assert(x.events == expected && y.events == expected);
            expected.clear();
        }
    }
    assert(a.rollovers > 0 && b.rollovers > 0 && b.rollovers < a.rollovers);
    std::printf("4096 deferred texture groups matched, CS records %u -> %u, chunk rollovers %u -> %u\n",
                oldCommands, newCommands, a.rollovers, b.rollovers);
}
