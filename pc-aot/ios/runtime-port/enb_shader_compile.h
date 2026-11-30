/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include <d3d9.h>
#include <string>
#include <vector>

// EnbEffectExec::Compile callback for standalone D3D9 Shader Model 3 HLSL.
// Replaces bytecode on success, clears it on failure and appends diagnostics.
bool enb_compile_sm3(const std::string& hlsl, const std::string& entry, const std::string& profile,
                     std::vector<DWORD>& bytecode, std::string& log);
