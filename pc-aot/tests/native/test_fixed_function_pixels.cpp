// Feed normal D3D9 state changes and draw calls through a real Vulkan device.
#include "../../experiments/d3d9-postprocess/postprocess.h"
#include <SDL.h>
#include <SDL_vulkan.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>

static void check(HRESULT hr, const char* operation) {
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s: 0x%08x\n", operation, unsigned(hr));
        throw std::runtime_error(operation);
    }
}
#define CHECK(call) check((call), #call)

static DWORD bits(float value) {
    DWORD result;
    std::memcpy(&result, &value, sizeof result);
    return result;
}

static constexpr unsigned size = 16;
struct Vertex { float x, y, z, rhw; DWORD color; float u, v; };
static const Vertex vertices[] = {
    {-0.5f,-0.5f,0,1,0x5081c2e3,0,0}, {15.5f,-0.5f,0,1,0xf0445599,1,0},
    {-0.5f,15.5f,0,1,0x30662211,0,1}, {15.5f,15.5f,0,1,0xa0aadd55,1,1}
};

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO) || SDL_Vulkan_LoadLibrary(nullptr)) return 2;
    auto* window = SDL_CreateWindow("fixed-function pixel check", 0, 0, 64, 64,
                                    SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN);
    if (!window) return 3;
    PostFXRef<IDirect3D9> d3d;
    *d3d.put() = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d.get()) return 4;
    D3DPRESENT_PARAMETERS p{};
    p.Windowed = TRUE;
    p.SwapEffect = D3DSWAPEFFECT_DISCARD;
    p.BackBufferFormat = D3DFMT_A8R8G8B8;
    p.BackBufferWidth = size;
    p.BackBufferHeight = size;
    p.hDeviceWindow = reinterpret_cast<HWND>(window);
    PostFXRef<IDirect3DDevice9> d;
    CHECK(d3d->CreateDevice(0,D3DDEVTYPE_HAL,p.hDeviceWindow,D3DCREATE_HARDWARE_VERTEXPROCESSING,&p,d.put()));
    PostFXRef<IDirect3DSurface9> rt, output;
    CHECK(d->CreateRenderTarget(size,size,D3DFMT_A8R8G8B8,D3DMULTISAMPLE_NONE,0,FALSE,rt.put(),nullptr));
    CHECK(d->CreateOffscreenPlainSurface(size,size,D3DFMT_A8R8G8B8,D3DPOOL_SYSTEMMEM,output.put(),nullptr));
    CHECK(d->SetRenderTarget(0,rt.get()));
    CHECK(d->SetRenderState(D3DRS_LIGHTING,FALSE));
    CHECK(d->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE));
    CHECK(d->SetRenderState(D3DRS_ZENABLE,FALSE));
    CHECK(d->SetRenderState(D3DRS_TEXTUREFACTOR,0x7da8532d));
    CHECK(d->SetFVF(D3DFVF_XYZRHW|D3DFVF_DIFFUSE|D3DFVF_TEX1));
    PostFXRef<IDirect3DTexture9> texture[2];
    for (unsigned s=0;s<2;++s) {
        CHECK(d->CreateTexture(4,4,1,0,D3DFMT_A8R8G8B8,D3DPOOL_MANAGED,texture[s].put(),nullptr));
        D3DLOCKED_RECT lock{};
        CHECK(texture[s]->LockRect(0,&lock,nullptr,0));
        for (unsigned y=0;y<4;++y) {
            auto* row=reinterpret_cast<DWORD*>(static_cast<char*>(lock.pBits)+y*lock.Pitch);
            for (unsigned x=0;x<4;++x)
                row[x]=D3DCOLOR_ARGB((25+23*x+17*y+67*s)%256,(75+31*x+16*y+51*s)%256,
                    (36+11*x+39*y+19*s)%256,(29+43*x+12*y+41*s)%256);
        }
        CHECK(texture[s]->UnlockRect(0));
        CHECK(d->SetTexture(s,texture[s].get()));
        CHECK(d->SetTextureStageState(s,D3DTSS_TEXCOORDINDEX,0));
    }
    auto state=[&](DWORD s,D3DTEXTURESTAGESTATETYPE t,DWORD v){ CHECK(d->SetTextureStageState(s,t,v)); };
    state(0,D3DTSS_CONSTANT,0x68b19547);
    state(0,D3DTSS_BUMPENVMAT00,bits(0.25f));
    state(0,D3DTSS_BUMPENVMAT11,bits(0.5f));
    state(0,D3DTSS_BUMPENVLSCALE,bits(0.75f));
    state(0,D3DTSS_BUMPENVLOFFSET,bits(0.125f));
    state(1,D3DTSS_COLORARG1,D3DTA_TEXTURE);
    state(1,D3DTSS_ALPHAARG1,D3DTA_TEXTURE);

    std::ofstream out(argv[1],std::ios::binary);
    const D3DTEXTURESTAGESTATETYPE rgb[]={D3DTSS_COLORARG0,D3DTSS_COLORARG1,D3DTSS_COLORARG2};
    const D3DTEXTURESTAGESTATETYPE alpha[]={D3DTSS_ALPHAARG0,D3DTSS_ALPHAARG1,D3DTSS_ALPHAARG2};
    for (unsigned op=D3DTOP_SELECTARG1;op<=D3DTOP_LERP;++op)
    for (unsigned pos=0;pos<3;++pos)
    for (unsigned path=0;path<3;++path) {
        DWORD a[]={D3DTA_TFACTOR,D3DTA_DIFFUSE,D3DTA_CURRENT};
        a[pos]=D3DTA_TEXTURE;
        DWORD b[]={D3DTA_TFACTOR,D3DTA_DIFFUSE,D3DTA_CONSTANT|D3DTA_COMPLEMENT};
        if (path) std::memcpy(b,a,sizeof b);
        if (path==2) {
            b[0]|=D3DTA_COMPLEMENT;
            b[1]|=D3DTA_ALPHAREPLICATE;
        }
        state(0,D3DTSS_COLOROP,path==2?D3DTOP_SELECTARG1:op);
        state(0,D3DTSS_ALPHAOP,path?op:D3DTOP_SELECTARG1);
        for (unsigned i=0;i<3;++i) { state(0,rgb[i],a[i]);state(0,alpha[i],b[i]); }
        bool bump=op==D3DTOP_BUMPENVMAP || op==D3DTOP_BUMPENVMAPLUMINANCE;
        state(1,D3DTSS_COLOROP,bump?D3DTOP_SELECTARG1:D3DTOP_DISABLE);
        state(1,D3DTSS_ALPHAOP,bump?D3DTOP_SELECTARG1:D3DTOP_DISABLE);
        CHECK(d->Clear(0,nullptr,D3DCLEAR_TARGET,0xf1b315f9,1,0));
        CHECK(d->BeginScene());
        CHECK(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,vertices,sizeof(Vertex)));
        CHECK(d->EndScene());
        CHECK(d->GetRenderTargetData(rt.get(),output.get()));
        D3DLOCKED_RECT locked{};
        CHECK(output->LockRect(&locked,nullptr,D3DLOCK_READONLY));
        for (unsigned row=0;row<size;++row)
            out.write(static_cast<const char*>(locked.pBits)+row*locked.Pitch,size*4);
        CHECK(output->UnlockRect());
    }
    out.close();
    return out?0:5;
}
