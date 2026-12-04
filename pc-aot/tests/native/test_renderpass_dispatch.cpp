// Forward production DXVK attachment descriptions to the actual Vulkan driver.
#include "dxvk_renderpass.h"
#include <SDL.h>
#include <SDL_vulkan.h>
#include <cstdio>
#include <stdexcept>

using namespace dxvk;

namespace {
PFN_vkCreateRenderPass driverCreate;
std::vector<VkAttachmentDescription> captured;
unsigned calls = 0;

void expect(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

VkResult VKAPI_CALL capture(VkDevice device, const VkRenderPassCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkRenderPass* pass) {
  ++calls;
  captured.assign(info->pAttachments, info->pAttachments + info->attachmentCount);
  return driverCreate(device, info, allocator, pass);
}

void exercise(const Rc<vk::DeviceFn>& device, bool color) {
  DxvkRenderPassFormat format;
  if (color)
    format.color[0] = {VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  else
    format.depth = {VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
  DxvkRenderPass pass(device, format);
  expect(pass.getDefaultHandle() != VK_NULL_HANDLE, "create default render pass");
  const VkImageAspectFlags first = color ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
  auto check = [&](VkImageAspectFlags mask, bool forceClear) {
    DxvkRenderPassOps ops;
    ops.discardAfterClearPass = mask;
    auto load = [&](VkImageAspectFlags bit) {
      return (!forceClear && (mask & bit)) ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_CLEAR;
    };
    auto store = [&](VkImageAspectFlags bit) {
      return (mask & bit) ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
    };
    ops.colorOps[0].loadOp = load(VK_IMAGE_ASPECT_COLOR_BIT);
    ops.depthOps.loadOpD = load(VK_IMAGE_ASPECT_DEPTH_BIT);
    ops.depthOps.loadOpS = load(VK_IMAGE_ASPECT_STENCIL_BIT);
    unsigned before = calls;
    VkRenderPass handle = pass.getHandle(ops);
    expect(handle != VK_NULL_HANDLE && calls == before + 1 && captured.size() == 1, "emit distinct variant");
    const auto& desc = captured.front();
    expect(desc.loadOp == load(first) && desc.storeOp == store(first), "color/depth load/store mismatch");
    if (!color)
      expect(desc.stencilLoadOp == load(VK_IMAGE_ASPECT_STENCIL_BIT) &&
             desc.stencilStoreOp == store(VK_IMAGE_ASPECT_STENCIL_BIT), "stencil load/store mismatch");
    expect(handle == pass.getHandle(ops) && calls == before + 1, "reuse cached variant");
    return handle;
  };
  const VkRenderPass noDiscard = check(0, false);
  check(first, false);
  if (!color) {
    check(VK_IMAGE_ASPECT_STENCIL_BIT, false);
    check(first | VK_IMAGE_ASPECT_STENCIL_BIT, false);
  }
  // All load ops now match noDiscard; the store mask alone must separate the handles.
  expect(noDiscard != check(first, true), "store mask missing from cache comparison");
}
}

int main() {
  try {
    expect(SDL_Init(SDL_INIT_VIDEO) == 0 && SDL_Vulkan_LoadLibrary(nullptr) == 0, "load SDL Vulkan");
    vk::LibraryFn loader;
    VkInstanceCreateInfo createInstance{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    VkInstance instance{};
    expect(loader.vkCreateInstance(&createInstance, nullptr, &instance) == VK_SUCCESS, "create instance");
    Rc<vk::InstanceFn> instanceFn = new vk::InstanceFn(true, instance);
    uint32_t count = 0;
    expect(instanceFn->vkEnumeratePhysicalDevices(instance, &count, nullptr) == VK_SUCCESS && count, "find adapter");
    std::vector<VkPhysicalDevice> adapters(count);
    expect(instanceFn->vkEnumeratePhysicalDevices(instance, &count, adapters.data()) == VK_SUCCESS, "list adapters");
    instanceFn->vkGetPhysicalDeviceQueueFamilyProperties(adapters[0], &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    instanceFn->vkGetPhysicalDeviceQueueFamilyProperties(adapters[0], &count, families.data());
    uint32_t family = 0;
    while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
    expect(family < count, "find graphics queue");
    float priority = 1;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo createDevice{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    createDevice.queueCreateInfoCount = 1;
    createDevice.pQueueCreateInfos = &queue;
    VkDevice device{};
    expect(instanceFn->vkCreateDevice(adapters[0], &createDevice, nullptr, &device) == VK_SUCCESS, "create device");
    Rc<vk::DeviceFn> deviceFn = new vk::DeviceFn(true, instance, device);
    driverCreate = deviceFn->vkCreateRenderPass;
    deviceFn->vkCreateRenderPass = capture;
    exercise(deviceFn, true);
    exercise(deviceFn, false);
    std::printf("Verified %u real vkCreateRenderPass calls and cache reuse\n", calls);
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
}
