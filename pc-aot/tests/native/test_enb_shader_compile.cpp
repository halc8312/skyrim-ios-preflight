/* SPDX-License-Identifier: GPL-3.0-only */
// Host fixture for the callback, using the pinned vkd3d-shader headers and a fake compiler.
#include "enb_shader_compile.h"

#include <cassert>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vkd3d_shader.h>

namespace {
enum class Reply { Good, Failed, SilentFailure, NullCode, ShortCode, PartialWord, BadVersion, NoEnd };
constexpr char hlsl[] = "float4 main(float4 color : COLOR0) : COLOR0 { return color; }";
Reply reply = Reply::Good;
const char* expectedProfile = "ps_3_0";
DWORD expectedVersion = D3DPS_VERSION(3, 0);
unsigned compileCalls = 0;
unsigned outstandingCode = 0;
unsigned outstandingMessages = 0;
}

int vkd3d_shader_compile(const vkd3d_shader_compile_info* info, vkd3d_shader_code* code, char** messages) {
    ++compileCalls;
    assert(info->type == VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO);
    assert(info->source_type == VKD3D_SHADER_SOURCE_HLSL);
    assert(info->target_type == VKD3D_SHADER_TARGET_D3D_BYTECODE);
    assert(info->log_level == VKD3D_SHADER_LOG_WARNING);
    assert(info->source.size == sizeof(hlsl) - 1);
    assert(std::memcmp(info->source.code, hlsl, info->source.size) == 0);

    const auto& source = *static_cast<const vkd3d_shader_hlsl_source_info*>(info->next);
    assert(source.type == VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO);
    assert(std::strcmp(source.entry_point, "main") == 0);
    assert(std::strcmp(source.profile, expectedProfile) == 0);

    const DWORD words[] = {
        reply == Reply::BadVersion ? DWORD{D3DPS_VERSION(4, 0)} : expectedVersion,
        0x12345678,
        reply == Reply::NoEnd ? DWORD{0} : DWORD{D3DSIO_END},
    };
    if (reply != Reply::NullCode) {
        auto* data = std::malloc(sizeof(words));
        assert(data);
        std::memcpy(data, words, sizeof(words));
        code->code = data;
        ++outstandingCode;
    }
    code->size = sizeof(words);
    if (reply == Reply::ShortCode)
        code->size = sizeof(DWORD);
    if (reply == Reply::PartialWord)
        --code->size;

    if (reply == Reply::Good || reply == Reply::Failed) {
        const char* text = reply == Reply::Good ? "warning: fixture\n" : "error: fixture\n";
        *messages = static_cast<char*>(std::malloc(std::strlen(text) + 1));
        assert(*messages);
        std::strcpy(*messages, text);
        ++outstandingMessages;
    }
    return reply == Reply::Failed || reply == Reply::SilentFailure ? -1 : 0;
}

void vkd3d_shader_free_shader_code(vkd3d_shader_code* code) {
    if (code->code) {
        assert(outstandingCode == 1);
        --outstandingCode;
        std::free(const_cast<void*>(code->code));
    }
    *code = {};
}

void vkd3d_shader_free_messages(char* messages) {
    assert(outstandingMessages == 1);
    --outstandingMessages;
    std::free(messages);
}

int main() {
    std::vector<DWORD> code{42};
    std::string log = "existing\n";
    assert(enb_compile_d3d9(hlsl, "main", "ps_3_0", code, log));
    assert((code == std::vector<DWORD>{D3DPS_VERSION(3, 0), 0x12345678, D3DSIO_END}));
    assert(log == "existing\nwarning: fixture\n");
    assert(!outstandingCode && !outstandingMessages);

    const auto invalid = [&](const std::string& entry, const char* profile, const char* message) {
        log.clear();
        code = {42};
        assert(!enb_compile_d3d9(hlsl, entry, profile, code, log));
        assert(code.empty());
        assert(log.find(message) != std::string::npos);
    };
    invalid("main", "ps_4_0", "profile");
    invalid("main", "PS_3_0", "profile");
    invalid("", "ps_3_0", "entry point");
    invalid(std::string("main\0x", 6), "ps_3_0", "entry point");
    assert(compileCalls == 1);

    for (const auto failure : {Reply::Failed, Reply::SilentFailure, Reply::NullCode, Reply::ShortCode,
                               Reply::PartialWord, Reply::BadVersion, Reply::NoEnd}) {
        reply = failure;
        const char* diagnostic = "vkd3d-shader";
        if (failure == Reply::Failed)
            diagnostic = "error: fixture";
        invalid("main", "ps_3_0", diagnostic);
        assert(!outstandingCode && !outstandingMessages);
    }
    assert(compileCalls == 8);

    reply = Reply::Good;
    for (const auto& profile : {std::pair{"ps_2_0", DWORD{D3DPS_VERSION(2, 0)}},
                                std::pair{"ps_2_b", DWORD{D3DPS_VERSION(2, 2)}},
                                std::pair{"vs_2_a", DWORD{D3DVS_VERSION(2, 1)}},
                                std::pair{"vs_3_0", DWORD{D3DVS_VERSION(3, 0)}}}) {
        expectedProfile = profile.first;
        expectedVersion = profile.second;
        assert(enb_compile_d3d9(hlsl, "main", expectedProfile, code, log));
        assert((code == std::vector<DWORD>{expectedVersion, 0x12345678, D3DSIO_END}));
        assert(!outstandingCode && !outstandingMessages);
    }
    assert(compileCalls == 12);
}
