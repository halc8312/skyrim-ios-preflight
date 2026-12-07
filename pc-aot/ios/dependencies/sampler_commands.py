"""Submit adjacent dirty D3D9 sampler binds together on the DXVK command stream."""


def adapt(name, text, once):
    if name.endswith('d3d9_device.h'):
        text = once(text, '    void BindSampler(DWORD Sampler);',
                    '    auto MakeSamplerBind(DWORD Sampler);\n    void BindSampler(DWORD Sampler);')
        member = '      D3D9SamplerKeyEq>             m_samplers;'
        return once(text, member, member + '\n    using SamplerEntry = decltype(m_samplers)::value_type;')

    text = once(text, '  void D3D9DeviceEx::BindSampler(DWORD Sampler) {',
                      '  auto D3D9DeviceEx::MakeSamplerBind(DWORD Sampler) {')
    text = once(text, '''    EmitCs([this,
      cSlot = slot,
      cKey  = key
    ] (DxvkContext* ctx) {
      auto pair = m_samplers.find(cKey);''', '''    return [this, cSlot = slot, cKey = key]
    (DxvkContext* ctx, const SamplerEntry*& previous) {
      if (previous && D3D9SamplerKeyEq()(previous->first, cKey)) {
        ctx->bindResourceSampler(cSlot, previous->second);
        return;
      }
      auto pair = m_samplers.find(cKey);''')
    text = once(text, '''      if (pair != m_samplers.end()) {
        ctx->bindResourceSampler''', '''      if (pair != m_samplers.end()) {
        previous = &*pair;
        ctx->bindResourceSampler''')
    text = once(text, '''        m_samplers.insert(std::make_pair(cKey, sampler));''',
                      '''        auto entry = m_samplers.insert(std::make_pair(cKey, sampler));
        previous = &*entry.first;''')
    text = once(text, '''        m_samplerCount++;
      }
      catch (const DxvkError& e) {
        Logger::err(e.message());
      }
    });''', '''        m_samplerCount++;
      }
      catch (const DxvkError& e) {
        Logger::err(e.message());
      }
    };
  }

  void D3D9DeviceEx::BindSampler(DWORD sampler) {
    EmitCs([bind = MakeSamplerBind(sampler)](DxvkContext* ctx) {
      const SamplerEntry* previous = nullptr;
      bind(ctx, previous);
    });''')
    # BindSampler also serves unpaired slots during device reset. No cached
    # pointer crosses a CS record, reset, or explicit draw/query boundary.
    return once(text, '''    for (uint32_t i : bit::BitMask(mask))
      BindSampler(i);''', '''    bit::BitMask slots(mask);
    for (auto it = slots.begin(); it != slots.end();) {
      const uint32_t firstSlot = *it++;
      if (it == slots.end()) {
        BindSampler(firstSlot);
        break;
      }
      auto first = MakeSamplerBind(firstSlot);
      auto second = MakeSamplerBind(*it++);
      EmitCs([first = std::move(first), second = std::move(second)](DxvkContext* ctx) {
        const SamplerEntry* previous = nullptr;
        first(ctx, previous);
        second(ctx, previous);
      });
    }''')
