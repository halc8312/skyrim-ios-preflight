// SPDX-License-Identifier: GPL-3.0-only
#include <SDL.h>
#include <SDL_vulkan.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../../experiments/d3d9-postprocess/postprocess.h"

extern "C" unsigned long constantUploads();
static void require(bool pass, const char* expr, unsigned line) {
    if (!pass) { std::fprintf(stderr, "line %u: %s\n", line, expr); std::abort(); }
}
#define EXPECT(x) require((x), #x, __LINE__)
#define CHECK(x) EXPECT(SUCCEEDED(x))
#include "d3d9_fvf_pixels.h"

int main() {
    SDL_SetMainReady();
    EXPECT(SDL_Init(SDL_INIT_VIDEO) == 0);
    EXPECT(SDL_Vulkan_LoadLibrary(nullptr) == 0);
    SDL_Window* window = SDL_CreateWindow("constants", 0, 0, 64, 32, SDL_WINDOW_HIDDEN | SDL_WINDOW_VULKAN);
    EXPECT(window);
    PostFXRef<IDirect3D9> d3d;
    *d3d.put() = Direct3DCreate9(D3D_SDK_VERSION);
    EXPECT(d3d.get());
    PostFXRef<IDirect3DDevice9> device;
    D3DPRESENT_PARAMETERS params{};
    params.Windowed = TRUE;
    params.hDeviceWindow = reinterpret_cast<HWND>(window);
    params.BackBufferFormat = D3DFMT_A8R8G8B8;
    params.BackBufferWidth = 64; params.BackBufferHeight = 32;
    params.SwapEffect = D3DSWAPEFFECT_DISCARD;
    CHECK(d3d->CreateDevice(0, D3DDEVTYPE_HAL, params.hDeviceWindow, D3DCREATE_HARDWARE_VERTEXPROCESSING, &params, device.put()));
    constexpr unsigned w = 64, h = 16;
    PostFXRef<IDirect3DSurface9> target, output;
    CHECK(device->CreateRenderTarget(w,h,D3DFMT_A8R8G8B8,D3DMULTISAMPLE_NONE,0,FALSE,target.put(),nullptr));
    CHECK(device->SetRenderTarget(0,target.get()));
    CHECK(device->SetDepthStencilSurface(nullptr));
    CHECK(device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE));
    CHECK(device->SetRenderState(D3DRS_LIGHTING,FALSE));
    CHECK(device->SetRenderState(D3DRS_ZENABLE,FALSE));
    CHECK(device->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE));
    CHECK(device->SetRenderState(D3DRS_SCISSORTESTENABLE,TRUE));
    // Authored ps_2_0 bytecode: mov oC0, c0 (or c2).
    DWORD shader[] = {0xffff0200,0x02000001,0x800f0800,0xa0e40000,0x0000ffff};
    PostFXRef<IDirect3DPixelShader9> c0, c2;
    CHECK(device->CreatePixelShader(shader,c0.put()));
    shader[3] += 2;
    CHECK(device->CreatePixelShader(shader,c2.put()));
    CHECK(device->SetPixelShader(c0.get()));
    CHECK(device->Clear(0,nullptr,D3DCLEAR_TARGET,0x12345678,1,0));
    struct Vertex { float x,y,z,rhw; DWORD color; };
    const Vertex quad[] = {{-.5f,-.5f,0,1,~0u},{w-.5f,-.5f,0,1,~0u},{-.5f,h-.5f,0,1,~0u},{w-.5f,h-.5f,0,1,~0u}};
    std::array<uint32_t,w> expected{};
    const std::array<std::array<float,4>,4> colors={{{1,0,0,1},{0,1,0,1},{0,0,1,1},{1,1,1,1}}};
    const uint32_t packed[]={0xffff0000,0xff00ff00,0xff0000ff,0xffffffff};
    PostFXRef<IDirect3DStateBlock9> block;
    CHECK(device->BeginStateBlock());
    CHECK(device->SetPixelShaderConstantF(0, colors[2].data(), 1));
    CHECK(device->EndStateBlock(block.put()));
    CHECK(device->BeginScene());
    for (unsigned x=0; x<w; ++x) {
        RECT rect{LONG(x),0,LONG(x+1),LONG(h)};
        CHECK(device->SetScissorRect(&rect));
        unsigned color = (x / 8) % 4;
        // Switch to a shader that reads a larger register bank, then restore c0.
        bool upper = (x & 16) != 0;
        CHECK(device->SetPixelShader(upper ? c2.get() : c0.get()));
        if (x % 13 == 0 && !upper) {
            CHECK(block->Apply());
            color = 2;
        } else {
            CHECK(device->SetPixelShaderConstantF(upper ? 2 : 0,colors[color].data(),1));
        }
        float got[4]{};
        CHECK(device->GetPixelShaderConstantF(upper ? 2 : 0,got,1));
        EXPECT(std::memcmp(got,colors[color].data(),sizeof(got)) == 0);
        expected[x]=packed[color];
        CHECK(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,quad,sizeof(Vertex)));
    }
    CHECK(device->EndScene());
    CHECK(device->CreateOffscreenPlainSurface(w,h,D3DFMT_A8R8G8B8,D3DPOOL_SYSTEMMEM,output.put(),nullptr));
    CHECK(device->GetRenderTargetData(target.get(),output.get()));
    D3DLOCKED_RECT locked{};
    CHECK(output->LockRect(&locked,nullptr,D3DLOCK_READONLY));
    uint32_t hash = 2166136261u;
    for (unsigned y=0; y<h; ++y) {
        const auto* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(locked.pBits) + y*locked.Pitch);
        for (unsigned x=0; x<w; ++x) {
            EXPECT(row[x] == expected[x]);
            hash = (hash ^ row[x]) * 16777619u;
        }
    }
    CHECK(output->UnlockRect());
    std::printf("pixel_checksum=%08x uploads=%lu pixels=%u\n",hash,constantUploads(),w*h);
    checkFvf(d3d.get(), device.get(), params);
}
