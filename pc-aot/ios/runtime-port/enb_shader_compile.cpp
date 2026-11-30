/* SPDX-License-Identifier: GPL-3.0-only */
#include "enb_shader_compile.h"

#include <cstring>
#include <vkd3d_shader.h>

namespace {
struct CompileOutput {
    vkd3d_shader_code code{};
    char* messages = nullptr;

    ~CompileOutput() {
        if (messages)
            vkd3d_shader_free_messages(messages);
        vkd3d_shader_free_shader_code(&code);
    }
};
}

bool enb_compile_sm3(const std::string& hlsl, const std::string& entry, const std::string& profile,
                     std::vector<DWORD>& bytecode, std::string& log) {
    bytecode.clear();

    DWORD version;
    if (profile == "ps_3_0")
        version = D3DPS_VERSION(3, 0);
    else if (profile == "vs_3_0")
        version = D3DVS_VERSION(3, 0);
    else {
        log += "ENB shaders require the ps_3_0 or vs_3_0 profile.\n";
        return false;
    }

    if (entry.empty() || entry.find('\0') != std::string::npos) {
        log += "Invalid ENB shader entry point.\n";
        return false;
    }

    const vkd3d_shader_hlsl_source_info source = {
        VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO, nullptr, entry.c_str(), {}, profile.c_str(),
    };
    const vkd3d_shader_compile_info info = {
        VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO, &source, {hlsl.data(), hlsl.size()},
        VKD3D_SHADER_SOURCE_HLSL, VKD3D_SHADER_TARGET_D3D_BYTECODE, nullptr, 0,
        VKD3D_SHADER_LOG_WARNING, "enb",
    };
    CompileOutput result;
    const int status = vkd3d_shader_compile(&info, &result.code, &result.messages);
    const bool hasMessage = result.messages && *result.messages;
    if (hasMessage)
        log += result.messages;
    if (status < 0) {
        if (!hasMessage)
            log += "vkd3d-shader could not compile the ENB shader (" + std::to_string(status) + ").\n";
        return false;
    }

    if (!result.code.code || result.code.size < 2 * sizeof(DWORD) || result.code.size % sizeof(DWORD)) {
        log += "vkd3d-shader returned malformed ENB shader bytecode.\n";
        return false;
    }

    bytecode.resize(result.code.size / sizeof(DWORD));
    std::memcpy(bytecode.data(), result.code.code, result.code.size);
    if (bytecode.front() != version || bytecode.back() != D3DSIO_END) {
        bytecode.clear();
        log += "vkd3d-shader returned invalid D3D9 shader version or end tokens.\n";
        return false;
    }
    return true;
}
