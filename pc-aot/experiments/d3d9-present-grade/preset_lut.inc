// SPDX-License-Identifier: GPL-3.0-only
// Included only in the normal host blitter, inside namespace dxvk.
namespace {
struct PresetLut {
  uint32_t edge = 0;
  std::vector<uint8_t> rgba;
};
struct LaunchColor {
  std::mutex mutex;
  std::atomic_bool frozen{false};
  std::atomic_bool gpuFailed{false};
  PresetLut lut;
};
LaunchColor& launchColor() {
  static LaunchColor policy;
  return policy;
}
const PresetLut& startupLut() {
  auto& policy = launchColor();
  if (!policy.frozen.load(std::memory_order_acquire)) {
    std::lock_guard<std::mutex> guard(policy.mutex);
    policy.frozen.store(true, std::memory_order_release);
  }
  return policy.lut;
}
bool hasLutBinding(const Rc<DxvkShader>& shader, uint32_t slot) {
  DxvkDescriptorSlotMapping slots;
  shader->defineResourceSlots(slots);
  auto binding = slots.getBindingId(slot);
  return binding < slots.bindingCount() && slots.bindingInfos()[binding].view == VK_IMAGE_VIEW_TYPE_2D;
}
void disableDeviceLut() {
  if (!launchColor().gpuFailed.exchange(true))
    Logger::warn("Presentation LUT unavailable on this device; restoring display colors");
}
}

// One explicit choice from the active profile, before a presentation device exists.
extern "C" bool skyrim_dxvk_configure_lut(unsigned edge, const uint8_t* rgba) {
  if (!rgba || edge < 2 || edge > 64) return false;
  auto& policy = launchColor();
  std::lock_guard<std::mutex> guard(policy.mutex);
  if (policy.frozen.load(std::memory_order_relaxed)) return false;
  try {
    policy.lut.rgba.assign(rgba, rgba + size_t(edge)*edge*edge*4);
  } catch (const std::bad_alloc&) {
    return false;
  }
  policy.lut.edge = edge;
  return true;
}

#ifdef SKYRIM_TEST_PRESET_LUT
static bool failNextUpload = false;
extern "C" void skyrim_test_fail_next_lut_upload() { failNextUpload = true; }
#endif

static bool uploadPresetLut(const PresetLut& lut, DxvkContext* ctx, const Rc<DxvkDevice>& device,
    Rc<DxvkImage>& image, Rc<DxvkImageView>& view, const std::vector<DxvkGammaCp>& gamma) try {
#ifdef SKYRIM_TEST_PRESET_LUT
  if (failNextUpload) {
    failNextUpload = false;
    throw std::bad_alloc();
  }
#endif
  const uint32_t n = lut.edge, width = std::max(n*n, uint32_t(gamma.size()));
  const VkExtent3D extent = { width, n+1, 1 };
  if (image == nullptr || image->info().extent != extent) {
    DxvkImageCreateInfo info = {};
    info.type = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R16G16B16A16_UNORM;
    info.sampleCount = VK_SAMPLE_COUNT_1_BIT;
    info.extent = extent;
    info.numLayers = info.mipLevels = 1;
    info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    info.stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    info.access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    auto next = device->createImage(info, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    DxvkImageViewCreateInfo vi = {};
    vi.type = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = info.format;
    vi.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    vi.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.numLevels = vi.numLayers = 1;
    view = device->createImageView(next, vi);
    image = next;

    // Upload the cube only on creation/resize. A game brightness change updates one row.
    std::vector<DxvkGammaCp> texels(size_t(n)*n*n);
    for (size_t i = 0; i < texels.size(); ++i) {
      const uint8_t* p = &lut.rgba[i*4];
      texels[i] = { uint16_t(p[0]*257), uint16_t(p[1]*257), uint16_t(p[2]*257), UINT16_MAX };
    }
    ctx->updateImage(image, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, {n*n,n,1},
      texels.data(), sizeof(DxvkGammaCp)*n*n, sizeof(DxvkGammaCp)*texels.size());
  }
  // D3D9 supplies at most 256 control points (the original gamma texture uses all 16 bits).
  std::vector<DxvkGammaCp> row = gamma;
  if (row.empty()) row.resize(1);
  row[0].a = uint16_t(gamma.size());
  ctx->updateImage(image, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,int32_t(n),0}, {uint32_t(row.size()),1,1},
    row.data(), sizeof(DxvkGammaCp)*row.size(), sizeof(DxvkGammaCp)*row.size());
  return true;
} catch (const DxvkError&) {
  return false;
} catch (const std::bad_alloc&) {
  return false;
}
