// SPDX-License-Identifier: GPL-3.0-only
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <unordered_map>
#include <utility>
#include <vector>
#include "util_bit.h"

namespace bit = dxvk::bit;
using DWORD = unsigned;
using D3D9SamplerKeyEq = std::equal_to<unsigned>;
struct DxvkError { const char* message() const { return "sampler creation failed"; } };
struct Logger { static void err(const char*) {} };
struct DxvkContext {
  std::vector<std::pair<unsigned,unsigned>> binds;
  void bindResourceSampler(unsigned slot, unsigned sampler) { binds.emplace_back(slot,sampler); }
};
struct FakeDevice {
  unsigned next = 0;
  std::vector<unsigned> attempted;
  unsigned createSampler(unsigned key) {
    attempted.push_back(key);
    // Fail once and require retry. Different keys fail at different draw counts.
    if (key % 7 == 0 && !retried[key]) {
      retried[key] = true;
      throw DxvkError{};
    }
    return ++next;
  }
  std::unordered_map<unsigned,bool> retried;
};
struct Samplers : std::unordered_map<unsigned,unsigned> {
  unsigned lookups = 0;
  iterator find(unsigned key) { ++lookups; return std::unordered_map<unsigned,unsigned>::find(key); }
};
struct Engine {
  std::array<unsigned,21> keys{};
  FakeDevice backend;
  FakeDevice* m_dxvkDevice = &backend;
  Samplers m_samplers;
  using SamplerEntry = Samplers::value_type;
  unsigned m_samplerCount = 0, emitted = 0;
  uint32_t m_dirtySamplerStates = ~0u;
  std::vector<std::function<void(DxvkContext*)>> queue;
  DxvkContext ctx;
  template<class Command> void EmitCs(Command command) {
    ++emitted;
    queue.emplace_back(std::move(command));
  }
  void flush() {
    for (auto& command : queue) command(&ctx);
    queue.clear();
  }
};
struct Pinned : Engine {
#include "pinned.inc"
};
struct Staged : Engine {
#include "staged.inc"
};

int main() {
  Pinned old;
  Staged now;
  uint32_t rng = 67189;
  auto random = [&] { return rng = rng * 1664525u + 1013904223u; };
  uint64_t expectedCommands = 0;
  for (unsigned draw=0; draw<5000; ++draw) {
    // Includes zero, singleton, repeated, complete and disconnected odd-sized masks.
    uint32_t mask = random() & 0x1fffffu;
    switch (draw%7) {
      case 0: mask = 0; break;
      case 1: mask = 1u << (draw%21); break;
      case 2: mask = 0x1fffff; break;
      case 3: mask = 0x100005; break;
    }
    unsigned shared = random() % 300;
    for (unsigned slot=0; slot<21; ++slot)
      old.keys[slot] = now.keys[slot] = draw%3 ? shared : random()%1000;
    old.m_dirtySamplerStates = now.m_dirtySamplerStates = ~0u;
    old.UndirtySamplers(mask);
    now.UndirtySamplers(mask);
    assert(old.m_dirtySamplerStates == ~mask && now.m_dirtySamplerStates == ~mask);
    expectedCommands += (__builtin_popcount(mask) + 1)/2;
    if (draw%19 == 0) {
      // Direct single binds used by device reset continue to snapshot their key.
      old.BindSampler(0);
      now.BindSampler(0);
      ++expectedCommands;
    }
    old.queue.emplace_back([draw](DxvkContext* ctx) { ctx->bindResourceSampler(100,draw); });
    now.queue.emplace_back([draw](DxvkContext* ctx) { ctx->bindResourceSampler(100,draw); });
    if (draw%11 == 0 || draw == 4999) {
      old.flush();
      now.flush();
      assert(old.ctx.binds == now.ctx.binds);
      old.ctx.binds.clear();
      now.ctx.binds.clear();
      assert(old.backend.attempted == now.backend.attempted && old.m_samplerCount == now.m_samplerCount);
    }
  }
  assert(now.emitted == expectedCommands && now.emitted < old.emitted);
  assert(now.m_samplers.lookups < old.m_samplers.lookups && now.backend.retried.size() > 100);
  std::printf("draws=5000 commands=%u/%u lookups=%u/%u retries=%zu\n",
              old.emitted,now.emitted,old.m_samplers.lookups,now.m_samplers.lookups,now.backend.retried.size());
}
