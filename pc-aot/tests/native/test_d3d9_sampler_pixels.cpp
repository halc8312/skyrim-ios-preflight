// SPDX-License-Identifier: GPL-3.0-only
#include <SDL.h>
#include <SDL_vulkan.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include "../../experiments/d3d9-postprocess/postprocess.h"

extern "C" unsigned samplerMetric(unsigned);
static void require(bool pass, const char* expr, unsigned line) {
    if (!pass) { std::fprintf(stderr, "line %u: %s\n", line, expr); std::abort(); }
}
#define EXPECT(x) require((x), #x, __LINE__)
#define CHECK(x) EXPECT(SUCCEEDED(x))

int main() {
    SDL_SetMainReady();
    EXPECT(SDL_Init(SDL_INIT_VIDEO) == 0 && SDL_Vulkan_LoadLibrary(nullptr) == 0);
    SDL_Window* window = SDL_CreateWindow("samplers", 0, 0, 65, 16, SDL_WINDOW_HIDDEN | SDL_WINDOW_VULKAN);
    EXPECT(window);
    PostFXRef<IDirect3D9> d3d;
    *d3d.put() = Direct3DCreate9(D3D_SDK_VERSION);
    EXPECT(d3d.get());
    constexpr unsigned w = 65, h = 16;
    D3DPRESENT_PARAMETERS params{};
    params.Windowed = TRUE;
    params.hDeviceWindow = reinterpret_cast<HWND>(window);
    params.BackBufferFormat = D3DFMT_A8R8G8B8;
    params.BackBufferWidth = w; params.BackBufferHeight = h;
    params.SwapEffect = D3DSWAPEFFECT_DISCARD;
    PostFXRef<IDirect3DDevice9> device;
    CHECK(d3d->CreateDevice(0, D3DDEVTYPE_HAL, params.hDeviceWindow, D3DCREATE_HARDWARE_VERTEXPROCESSING, &params, device.put()));
    PostFXRef<IDirect3DSurface9> target, output;
    CHECK(device->CreateRenderTarget(w,h,D3DFMT_A8R8G8B8,D3DMULTISAMPLE_NONE,0,FALSE,target.put(),nullptr));
    CHECK(device->SetRenderTarget(0,target.get()));
    CHECK(device->SetDepthStencilSurface(nullptr));
    CHECK(device->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1));
    CHECK(device->SetRenderState(D3DRS_LIGHTING,FALSE));
    CHECK(device->SetRenderState(D3DRS_ZENABLE,FALSE));
    CHECK(device->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE));
    CHECK(device->SetRenderState(D3DRS_SCISSORTESTENABLE,TRUE));
    // Both texture stages sample at U=1.25: wrap uses left, clamp/mirror use right.
    // RGB multiplies the stages; the two distinct left colors expose swapped slots.
    constexpr uint32_t colors[2][2] = {{0xffff0000,0xffffffff},{0xff0000ff,0xffffffff}};
    PostFXRef<IDirect3DTexture9> textures[2];
    for (unsigned i=0; i<2; ++i) {
        CHECK(device->CreateTexture(2,1,1,0,D3DFMT_A8R8G8B8,D3DPOOL_MANAGED,textures[i].put(),nullptr));
        D3DLOCKED_RECT locked{};
        CHECK(textures[i]->LockRect(0,&locked,nullptr,0));
        auto* row = static_cast<uint32_t*>(locked.pBits);
        row[0] = colors[i][0];
        row[1] = colors[i][1];
        CHECK(textures[i]->UnlockRect(0));
        CHECK(device->SetTexture(i,textures[i].get()));
        CHECK(device->SetTextureStageState(i,D3DTSS_TEXCOORDINDEX,0));
        CHECK(device->SetTextureStageState(i,D3DTSS_COLOROP,i ? D3DTOP_MODULATE : D3DTOP_SELECTARG1));
        CHECK(device->SetTextureStageState(i,D3DTSS_COLORARG1,D3DTA_TEXTURE));
        CHECK(device->SetTextureStageState(i,D3DTSS_COLORARG2,D3DTA_CURRENT));
        CHECK(device->SetTextureStageState(i,D3DTSS_ALPHAOP,D3DTOP_SELECTARG1));
        CHECK(device->SetTextureStageState(i,D3DTSS_ALPHAARG1,D3DTA_TEXTURE));
    }
    struct Vertex { float x,y,z,rhw,u,v; };
    const Vertex quad[] = {{-.5f,-.5f,0,1,1.25f,.5f},{w-.5f,-.5f,0,1,1.25f,.5f},
                           {-.5f,h-.5f,0,1,1.25f,.5f},{w-.5f,h-.5f,0,1,1.25f,.5f}};
    std::array<uint32_t,w> expected{};
    CHECK(device->BeginScene());
    for (unsigned x=0; x<w; ++x) {
        RECT rect{LONG(x),0,LONG(x+1),LONG(h)};
        CHECK(device->SetScissorRect(&rect));
        bool right[] = { x % 4 == 1 || x % 4 == 2, x % 4 == 1 || x % 4 == 3 };
        for (unsigned i=0; i<2; ++i) {
            if (x == 62) right[i] = false;
            auto address = x >= 63 ? D3DTADDRESS_MIRROR : right[i] ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP;
            CHECK(device->SetSamplerState(i,D3DSAMP_ADDRESSU,address));
            // Unused border color varies per slot even when keys normalize to the same sampler.
            CHECK(device->SetSamplerState(i,D3DSAMP_BORDERCOLOR,(x+1)*(i+2)));
        }
        // The instrumented backend fails exactly the first mirror allocation. At x63
        // slot 0 retains wrap; slot 1 immediately retries and obtains mirror.
        if (x >= 63) { right[0] = x == 64; right[1] = true; }
        expected[x] = colors[0][right[0]] & colors[1][right[1]];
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
            if (row[x] != expected[x])
                std::fprintf(stderr,"(%u,%u) got %08x expected %08x\n",x,y,row[x],expected[x]);
            EXPECT(row[x] == expected[x]);
            hash = (hash ^ row[x]) * 16777619u;
        }
    }
    CHECK(output->UnlockRect());
    std::printf("checksum=%08x pixels=%u commands=%u lookups=%u binds=%u creates=%u failures=%u\n",
                hash,w*h,samplerMetric(0),samplerMetric(1),samplerMetric(2),samplerMetric(3),samplerMetric(4));
}
