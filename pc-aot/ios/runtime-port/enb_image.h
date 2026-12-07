/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <d3d9.h>
#include <map>
#include <memory>
#include <string>

extern "C" {
#include "enb_fx.h"
}
class EnbEffectExec;
struct EnbPresetImage {
    std::shared_ptr<IDirect3DTexture9> texture;
    size_t bytes = 0;
};
using EnbPresetImages = std::map<std::string, EnbPresetImage>;

// Bind file-backed images sampled by the active technique. Publish new images
// to the preset's cache only after every required resource for this effect loads.
bool enb_bind_images(IDirect3DDevice9* device, const char* directory, const EnbLowered& effect,
                     EnbEffectExec& exec, EnbPresetImages& cache, std::string& log);
