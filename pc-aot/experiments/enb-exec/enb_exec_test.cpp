/* SPDX-License-Identifier: GPL-3.0-only
 * Runs authored ENB-style effect files through EnbEffectExec on a real D3D9 device (native DXVK on a
 * software Vulkan driver here) and reads every output pixel back. No ENB binary, preset or game input. */
#include "enb_exec.h"
#include "enb_runtime.h"
#include "enb_shader_compile.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <fstream>
#include <unistd.h>
#include <sys/stat.h>
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <SDL_vulkan.h>

namespace {
void expect(bool ok, const char* what) { if (!ok) throw std::runtime_error(what); }
void tryCall(HRESULT r, const char* what) {
    if (FAILED(r)) { char b[96]; std::snprintf(b, sizeof b, "%s (0x%08x)", what, unsigned(r)); throw std::runtime_error(b); }
}
#define TRY(x) tryCall((x), #x)
void tryFrame(EnbRenderResult result, const char* what) {
    tryCall(result.status, what);
    expect(result.produced, what);
}
#define TRY_FRAME(x) tryFrame((x), #x)
bool failedWithoutFrame(EnbRenderResult result) { return FAILED(result.status) && !result.produced; }

template <class T> struct Ptr {
    T* p = nullptr;
    ~Ptr() { if (p) p->Release(); }
    T** put() { if (p) { p->Release(); p = nullptr; } return &p; }
    T* get() const { return p; }
    T* operator->() const { return p; }
};

constexpr DWORD quadrantColors[] = {0x23281030, 0xb4f0c060, 0x7f20ea10, 0xddcc4c20};

struct Frame {
    unsigned w, h;
    Ptr<IDirect3DTexture9> scene;
    Ptr<IDirect3DSurface9> output;
};

unsigned quadrant(unsigned x, unsigned y, unsigned w, unsigned h) { return (y >= h / 2 ? 2u : 0u) + (x >= w / 2 ? 1u : 0u); }

void makeFrame(IDirect3DDevice9* d, Frame& f, unsigned w, unsigned h) {
    f.w = w; f.h = h;
    TRY(d->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, f.scene.put(), nullptr));
    Ptr<IDirect3DSurface9> surface;
    TRY(f.scene->GetSurfaceLevel(0, surface.put()));
    for (unsigned i = 0; i < 4; ++i) {
        RECT area = {LONG(i & 1 ? w / 2 : 0), LONG(i & 2 ? h / 2 : 0), LONG(i & 1 ? w : w / 2), LONG(i & 2 ? h : h / 2)};
        TRY(d->ColorFill(surface.get(), &area, quadrantColors[i]));
    }
    TRY(d->CreateRenderTarget(w, h, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, f.output.put(), nullptr));
    TRY(d->ColorFill(f.output.get(), nullptr, 0xff00ff00)); // a stale green the effect must replace
}

// Compare each pixel with expected(channels in 0..255 order a,r,g,b), tolerance in 8-bit levels.
template <class Fn> void check(IDirect3DDevice9* d, Frame& f, Fn expectedOf, int tolerance, const char* what) {
    Ptr<IDirect3DSurface9> host;
    TRY(d->CreateOffscreenPlainSurface(f.w, f.h, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, host.put(), nullptr));
    TRY(d->GetRenderTargetData(f.output.get(), host.get()));
    D3DLOCKED_RECT lock{};
    TRY(host->LockRect(&lock, nullptr, D3DLOCK_READONLY));
    for (unsigned y = 0; y < f.h; ++y)
        for (unsigned x = 0; x < f.w; ++x) {
            DWORD got;
            std::memcpy(&got, static_cast<const char*>(lock.pBits) + y * lock.Pitch + x * 4, 4);
            const DWORD src = quadrantColors[quadrant(x, y, f.w, f.h)];
            int want[4];
            expectedOf(src, want);
            for (int c = 0; c < 4; ++c) {
                const int have = int((got >> (24 - 8 * c)) & 255);
                if (std::abs(have - want[c]) > tolerance) {
                    std::fprintf(stderr, "%s: pixel %u,%u channel %d got %d expected %d\n", what, x, y, c, have, want[c]);
                    host->UnlockRect();
                    throw std::runtime_error(what);
                }
            }
        }
    TRY(host->UnlockRect());
}

int channel(DWORD v, int c) { return int((v >> (24 - 8 * c)) & 255); }
int clamp255(float v) { return v < 0 ? 0 : v > 255 ? 255 : int(v + 0.5f); }

const char* effectA =
    "sampler2D S = sampler_state { Texture = <TextureColor>; MinFilter = Point; MagFilter = Point; AddressU = Clamp; AddressV = Clamp; };\n"
    "float4 Tint <string UIName=\"Tint\"; float UIMin=0.0; float UIMax=2.0;> = {1,1,1,1};\n"
    "float4 PS(float2 uv : TEXCOORD0) : COLOR { return tex2D(S, uv) * Tint; }\n"
    "technique Main <string UIName=\"A\";> { pass P0 { PixelShader = compile ps_2_0 PS(); AlphaBlendEnable = false; } }\n";

const char* effectB =
    "texture2D TextureColor;\n"
    "sampler2D S = sampler_state { Texture = <TextureColor>; MinFilter = Point; MagFilter = Point; AddressU = Clamp; AddressV = Clamp; };\n"
    "float4 Add = {0, 0, 0, 0};\n"
    "struct VS_OUT { float4 pos : POSITION; float2 uv : TEXCOORD0; };\n"
    "VS_OUT VS(float3 p : POSITION, float2 uv : TEXCOORD0) { VS_OUT o; o.pos = float4(p, 1); o.uv = uv; return o; }\n"
    "float4 PSInvert(VS_OUT i) : COLOR { float4 c = tex2D(S, i.uv); return float4(1 - c.rgb, c.a); }\n"
    "float4 PSHalf(VS_OUT i) : COLOR { float4 c = tex2D(S, i.uv); return float4(c.rgb * 0.5 + Add.rgb, c.a); }\n"
    "technique Two { pass P0 { VertexShader = compile vs_3_0 VS(); PixelShader = compile ps_3_0 PSInvert(); }\n"
    "                pass P1 { VertexShader = compile vs_3_0 VS(); PixelShader = compile ps_3_0 PSHalf(); } }\n"
    "technique One { pass P0 { VertexShader = compile vs_3_0 VS(); PixelShader = compile ps_3_0 PSInvert(); } }\n";

const char* effectNamedTarget =
    "sampler2D S = sampler_state { Texture = <TextureColor>; MinFilter = Point; MagFilter = Point; };\n"
    "sampler2D R = sampler_state { Texture = <RenderTarget64>; MinFilter = Point; MagFilter = Point; };\n"
    "struct VS_OUT { float4 pos : POSITION; float2 uv : TEXCOORD0; };\n"
    "VS_OUT VS(float3 p : POSITION, float2 uv : TEXCOORD0) { VS_OUT o; o.pos = float4(p, 1); o.uv = uv; return o; }\n"
    "float4 PSDown(VS_OUT i) : COLOR { return tex2D(S, i.uv) * 0.5; }\n"
    "float4 PSFinal(VS_OUT i) : COLOR { float4 c = tex2D(R, i.uv); return float4(c.rgb + 0.1, c.a); }\n"
    "technique T { pass Down { VertexShader = compile vs_3_0 VS(); PixelShader = compile ps_3_0 PSDown(); RenderTarget = RenderTarget64; }\n"
    "              pass Final { VertexShader = compile vs_3_0 VS(); PixelShader = compile ps_3_0 PSFinal(); } }\n";

const char* effectNamedOnly =
    "float4 PS(float2 uv : TEXCOORD0) : COLOR { return 0.5; }\n"
    "technique T { pass P { PixelShader = compile ps_2_0 PS(); RenderTarget = RenderTarget64; } }\n";

void unchangedDestination(IDirect3DDevice9* d, Frame& f, const char* what) {
    check(d, f, [](DWORD, int* want) {
        for (int c = 0; c < 4; ++c) want[c] = channel(0xff00ff00, c);
    }, 0, what);
}

void originalDestination(IDirect3DDevice9* d, Frame& f, const char* what) {
    check(d, f, [](DWORD src, int* want) {
        for (int c = 0; c < 4; ++c) want[c] = channel(src, c);
    }, 0, what);
}

const char* effectBadTarget =
    "float4 PS(float2 uv : TEXCOORD0) : COLOR { return 0.5; }\n"
    "technique T { pass A { PixelShader = compile ps_2_0 PS(); RenderTarget = SomethingElse; } pass B { PixelShader = compile ps_2_0 PS(); } }\n";

const char* effectNeedsBloom =
    "sampler2D S = sampler_state { Texture = <TextureColor>; MinFilter = Point; MagFilter = Point; };\n"
    "sampler2D B = sampler_state { Texture = <TextureBloom>; MinFilter = Point; MagFilter = Point; };\n"
    "float4 PS(float2 uv : TEXCOORD0) : COLOR { return tex2D(S, uv) + tex2D(B, uv); }\n"
    "technique T { pass P0 { PixelShader = compile ps_2_0 PS(); } }\n";

bool lowerAndLoad(IDirect3DDevice9* d, EnbEffectExec& exec, const char* text, std::string& log) {
    EnbLowered lowered;
    expect(enb_fx_lower(text, std::strlen(text), &lowered) == 0, "lowering");
    const bool ok = exec.load(d, lowered, enb_compile_d3d9, log);
    enb_lowered_free(&lowered);
    return ok;
}

struct GameState {
    Ptr<IDirect3DSurface9> target;
    Ptr<IDirect3DTexture9> texture;
    D3DVIEWPORT9 viewport = {3, 5, 20, 9, 0.25f, 0.75f};
    explicit GameState(IDirect3DDevice9* d) {
        TRY(d->CreateRenderTarget(40, 24, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, target.put(), nullptr));
        TRY(d->CreateTexture(4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, texture.put(), nullptr));
        TRY(d->SetRenderTarget(0, target.get()));
        TRY(d->SetViewport(&viewport));
        TRY(d->SetTexture(2, texture.get()));
        TRY(d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE));
        TRY(d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE));
        TRY(d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE));
        TRY(d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_REVSUBTRACT));
        TRY(d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, TRUE));
        TRY(d->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE));
        TRY(d->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_GREEN));
        TRY(d->SetSamplerState(2, D3DSAMP_MINFILTER, D3DTEXF_POINT));
        TRY(d->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE));
    }
    void verify(IDirect3DDevice9* d) const {
        Ptr<IDirect3DSurface9> rt;
        TRY(d->GetRenderTarget(0, rt.put()));
        expect(rt.get() == target.get(), "render target restored");
        D3DVIEWPORT9 v{};
        TRY(d->GetViewport(&v));
        expect(!std::memcmp(&v, &viewport, sizeof v), "viewport restored");
        Ptr<IDirect3DBaseTexture9> t;
        TRY(d->GetTexture(2, t.put()));
        expect(t.get() == texture.get(), "texture stage restored");
        DWORD value = 0;
        TRY(d->GetRenderState(D3DRS_ALPHABLENDENABLE, &value));
        expect(value == TRUE, "blend state restored");
        TRY(d->GetRenderState(D3DRS_SRCBLEND, &value)); expect(value == D3DBLEND_ONE, "source blend restored");
        TRY(d->GetRenderState(D3DRS_DESTBLEND, &value)); expect(value == D3DBLEND_ONE, "destination blend restored");
        TRY(d->GetRenderState(D3DRS_BLENDOP, &value)); expect(value == D3DBLENDOP_REVSUBTRACT, "blend op restored");
        TRY(d->GetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, &value)); expect(value == TRUE, "alpha mode restored");
        TRY(d->GetRenderState(D3DRS_COLORWRITEENABLE, &value));
        expect(value == D3DCOLORWRITEENABLE_GREEN, "write mask restored");
        TRY(d->GetSamplerState(2, D3DSAMP_MINFILTER, &value));
        expect(value == D3DTEXF_POINT, "sampler restored");
        TRY(d->GetFVF(&value));
        expect(value == (D3DFVF_XYZ | D3DFVF_DIFFUSE), "FVF restored");
    }
};

// Independent game draw after the effect. Leave its restored render target,
// blend factors, operation and colour mask alone; only the green channel changes.
void checkNextGameDraw(IDirect3DDevice9* d) {
    Frame result; result.w = 40; result.h = 24;
    TRY(d->GetRenderTarget(0, result.output.put()));
    TRY(d->ColorFill(result.output.get(), nullptr, 0xff118033));
    D3DVIEWPORT9 v = {0, 0, result.w, result.h, 0, 1};
    TRY(d->SetViewport(&v));
    TRY(d->SetRenderState(D3DRS_ZENABLE, FALSE));
    TRY(d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
    TRY(d->SetRenderState(D3DRS_FOGENABLE, FALSE));
    TRY(d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE));
    TRY(d->SetVertexShader(nullptr)); TRY(d->SetPixelShader(nullptr));
    TRY(d->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE));
    TRY(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    TRY(d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE));
    TRY(d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1));
    TRY(d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE));
    TRY(d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE));
    struct Vertex { float x, y, z, rhw; DWORD color; };
    const Vertex q[] = {{-0.5f,-0.5f,0,1,0xff002000}, {39.5f,-0.5f,0,1,0xff002000},
                        {-0.5f,23.5f,0,1,0xff002000}, {39.5f,23.5f,0,1,0xff002000}};
    TRY(d->BeginScene()); TRY(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,q,sizeof(Vertex))); TRY(d->EndScene());
    check(d,result,[](DWORD,int* want){ want[0]=255; want[1]=17; want[2]=96; want[3]=51; },0,"following game draw");
}

void passRasterChecks(IDirect3DDevice9* d, unsigned& checks) {
    const std::string prefix =
        "sampler2D S=sampler_state{Texture=<RenderTarget64>;MinFilter=Point;MagFilter=Point;};\n"
        "sampler2D Missing=sampler_state{Texture=<TextureBloom>;};\n"
        "float Cut; float4 Base(float2 uv:TEXCOORD0):COLOR{clip(uv.x-Cut);return float4(.25,.5,.75,1);}\n"
        "float4 Mix():COLOR{return float4(.75,.25,.5,.5);}\n"
        "float4 Need(float2 uv:TEXCOORD0):COLOR{return tex2D(Missing,uv);}\n"
        "float4 Copy(float2 uv:TEXCOORD0):COLOR{return tex2D(S,uv);}\n"
        "technique T {pass First {RenderTarget=RenderTarget64;PixelShader=compile ps_3_0 Base();}\n";
    const std::string states =
        "RenderTarget=RenderTarget64; AlphaBlendEnable=true; SrcBlend=SRCALPHA; DestBlend=D3DBLEND_INVSRCALPHA;"
        "BlendOp=RevSubtract; SeparateAlphaBlendEnable=false; ColorWriteEnable=D3DCOLORWRITEENABLE_GREEN | Alpha;";
    for (bool fail : {false, true}) {
        std::string fx = prefix+"pass Blend {"+states+"PixelShader=compile ps_3_0 "+(fail?"Need();":"Mix();")+
                         "} pass Last {PixelShader=compile ps_3_0 Copy();} }";
        Frame f; makeFrame(d,f,32,16);
        GameState game(d);
        EnbEffectExec exec; std::string log;
        expect(lowerAndLoad(d,exec,fx.c_str(),log),"load three-pass composite");
        float cut = 0;
        exec.setConstant("Cut", &cut, 1);
        auto result = exec.run(d,f.scene.get(),f.output.get(),{});
        if (fail) {
            expect(result.status==D3DERR_NOTFOUND && !result.produced,"missing input after setting blend state");
            unchangedDestination(d,f,"failed composite leaves final destination alone");
        } else {
            TRY_FRAME(result);
            check(d,f,[](DWORD,int* want){ want[0]=64; want[1]=64; want[2]=32; want[3]=191; },
                  1,"two draws to the same target followed by an unmasked copy");
            cut = 1;
            exec.setConstant("Cut", &cut, 1);
            TRY_FRAME(exec.run(d,f.scene.get(),f.output.get(),{}));
            check(d,f,[](DWORD,int* want){ for (int i=0;i<4;++i) want[i]=0; },
                  0,"discarded base pixels cannot reuse the previous composite");
        }
        game.verify(d);
        checkNextGameDraw(d);
        ++checks;
    }
    for (const char* bad : {"SrcBlend=Unsupported;", "BlendOp=ADD + 1;", "ColorWriteEnable=16;",
                            "SeparateAlphaBlendEnable=true;", "ColorWriteEnable=1;", "AlphaBlendEnable[0]=true;",
                            "RenderTarget=RenderTarget64 + 1;", "RenderTarget=RenderTarget32;ColorWriteEnable=3;",
                            "RenderTarget=RenderTarget64;ColorWriteEnable=RED | UNSUPPORTED;"}) {
        EnbEffectExec exec; std::string log;
        const std::string fx = prefix+"pass Bad {"+bad+"PixelShader=compile ps_3_0 Mix();}}";
        expect(!lowerAndLoad(d,exec,fx.c_str(),log) && !exec.techniqueCount() && !log.empty(),
               "unsupported state or unwritten destination must be reported");
    }
    ++checks;
}

void writeFile(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    out << text;
    expect(bool(out), "write preset file");
}

void frameOutputChecks(IDirect3DDevice9* d, const std::string& root, unsigned& checks) {
    const std::string ini = root + "/enbseries.ini", effects = root + "/EnbSeries/";
    Frame f;
    makeFrame(d, f, 32, 16);
    std::string log;
    // The existing depth fixture can compile, but there is no live depth texture.
    {
        writeFile(ini, "[EFFECT]\nEnableEffect=false\nEnableBloom=false\nEnableDepthOfField=false\n");
        EnbRuntime runtime;
        expect(!runtime.load(d, root.c_str(), enb_compile_d3d9, log), "all effects disabled");
        const auto result = runtime.run(d, f.scene.get(), f.output.get(), 3);
        expect(result.status == D3DERR_INVALIDCALL && !result.produced && !runtime.drawCount(), "off produces no output");
        unchangedDestination(d, f, "off preserves destination");
        ++checks;
    }
    {
        writeFile(ini, "[EFFECT]\nEnableEffect=false\nEnableBloom=false\nEnableDepthOfField=true\n");
        EnbRuntime runtime;
        expect(runtime.load(d, root.c_str(), enb_compile_d3d9, log), "depth-only preset loads");
        const auto result = runtime.run(d, f.scene.get(), f.output.get(), 3);
        expect(result.status == D3D_OK && !result.produced && !runtime.lastPlan().count && !runtime.drawCount(),
               "depth-only preset without depth is empty");
        unchangedDestination(d, f, "skipped plan preserves destination");
        ++checks;
    }

    writeFile(effects + "enbbloom.fx", effectA);
    {
        writeFile(ini, "[EFFECT]\nEnableEffect=false\nEnableBloom=true\nEnableDepthOfField=false\n");
        EnbRuntime runtime;
        expect(runtime.load(d, root.c_str(), enb_compile_d3d9, log), "bloom-only preset loads");
        const auto result = runtime.run(d, f.scene.get(), f.output.get(), 3);
        expect(result.status == D3D_OK && !result.produced && runtime.lastPlan().count == 1 &&
               runtime.drawCount() == 1, "an auxiliary draw is not a frame");
        unchangedDestination(d, f, "bloom-only preserves destination");
        ++checks;
    }

    const std::string main = effects + "enbeffect.fx", post = effects + "enbeffectpostpass.fx";
    writeFile(main, effectA);
    writeFile(post, effectNamedOnly);
    {
        writeFile(ini, "[EFFECT]\nEnableEffect=true\nEnableBloom=false\nEnableDepthOfField=false\nEnableEffectPostpass=true\n");
        EnbRuntime runtime;
        expect(runtime.load(d, root.c_str(), enb_compile_d3d9, log) && runtime.effectsLoaded() == 2,
               "main and terminal named effect load");
        expect(log.find("enbeffectpostpass.fx: first technique writes no stage output") != std::string::npos,
               "named-only stage reports why it cannot supply frame output");
        TRY_FRAME(runtime.run(d, f.scene.get(), f.output.get(), 3));
        expect(runtime.lastPlan().count == 1 && runtime.lastPlan().steps[0].effect == ENB_EFFECT_MAIN,
               "named-only terminal stage does not consume the final frame slot");
        originalDestination(d, f, "main still reaches final destination");
        TRY(d->ColorFill(f.output.get(), nullptr, 0xff00ff00));
        TRY(d->BeginScene());
        expect(failedWithoutFrame(runtime.run(d, f.scene.get(), f.output.get(), 3)), "a previous frame result is not reused");
        TRY(d->EndScene());
        unchangedDestination(d, f, "failed frame preserves destination");
        ++checks;
    }

    writeFile(main, effectNeedsBloom);
    writeFile(effects + "enbbloom.fx", effectNamedOnly);
    {
        writeFile(ini, "[EFFECT]\nEnableEffect=true\nEnableBloom=true\nEnableDepthOfField=false\nEnableEffectPostpass=false\n");
        EnbRuntime runtime;
        expect(runtime.load(d, root.c_str(), enb_compile_d3d9, log) && runtime.effectsLoaded() == 2, "named-only auxiliary loads");
        TRY_FRAME(runtime.run(d, f.scene.get(), f.output.get(), 3));
        expect(runtime.lastPlan().count == 1 && runtime.drawCount() == 1, "named-only auxiliary does not replace the neutral image");
        check(d, f, [](DWORD src, int* want) {
            want[0] = 255; // The existing neutral bloom texture is opaque black.
            for (int c = 1; c < 4; ++c) want[c] = channel(src, c);
        }, 0, "main samples neutral bloom");
        ++checks;
    }

    writeFile(main, effectA);
    writeFile(post, effectBadTarget);
    {
        writeFile(ini, "[EFFECT]\nEnableEffect=true\nEnableBloom=false\nEnableDepthOfField=false\nEnableEffectPostpass=true\n");
        EnbRuntime runtime;
        expect(runtime.load(d, root.c_str(), enb_compile_d3d9, log), "runtime failure fixture compiles");
        TRY(d->ColorFill(f.output.get(), nullptr, 0xff00ff00));
        const auto result = runtime.run(d, f.scene.get(), f.output.get(), 3);
        expect(result.status == D3DERR_NOTFOUND && !result.produced && runtime.drawCount() == 1,
               "earlier chain draw must not validate destination after terminal-stage failure");
        unchangedDestination(d, f, "late failure preserves destination");
        ++checks;
    }
    unlink(post.c_str());
}

// Four authored RGBA texels, with different alpha values and distinct red and blue.
const unsigned char palettePng[] = {
    0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,0x00,0x00,0x00,0x0d,0x49,0x48,0x44,0x52,
    0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x02,0x08,0x06,0x00,0x00,0x00,0x72,0xb6,0x0d,
    0x24,0x00,0x00,0x00,0x1a,0x49,0x44,0x41,0x54,0x78,0x9c,0x63,0xe0,0x97,0xb7,0xaf,
    0x3f,0xa0,0xd8,0x94,0xc0,0xf0,0x2f,0x40,0x43,0x50,0xe2,0x8e,0xe7,0x6b,0x00,0x32,
    0x1c,0x06,0x5f,0x89,0x5b,0x98,0x98,0x00,0x00,0x00,0x00,0x49,0x45,0x4e,0x44,0xae,
    0x42,0x60,0x82};
constexpr DWORD paletteColors[] = {0x7f0f1f3f, 0x60c02182, 0x11fe5028, 0xeb18dc49};

std::string paletteEffect(const std::string& path, bool mip = false) {
    return "texture2D Palette < string ResourceName = \"" + path + "\"; >;\n"
           "sampler2D S = sampler_state { Texture=<Palette>; MinFilter=Point; MagFilter=Point; MipFilter=Point; };\n"
           "float4 PS(float2 uv:TEXCOORD0):COLOR { return " +
           (mip ? "tex2Dlod(S, float4(uv,0,1))" : "tex2D(S,uv)") + "; }\n"
           "technique T { pass P { PixelShader=compile ps_3_0 PS(); } }\n";
}

std::string twoMipDds() {
    // 2x2 BGRA, padded first-level pitch of 12, and a tightly packed second level.
    std::string file(128 + 24 + 4, '\0');
    file.replace(0, 4, "DDS ");
    auto put = [&](size_t off, uint32_t v) {
        for (unsigned i = 0; i < 4; ++i) file[off + i] = char((v >> (i * 8)) & 255);
    };
    put(4,124); put(8,0x2100f); put(12,2); put(16,2); put(20,12); put(28,2); put(76,32);
    put(80,0x41); put(88,32); put(92,0xff0000); put(96,0xff00); put(100,0xff); put(104,0xff000000); put(108,0x401008);
    for (unsigned i = 0; i < 4; ++i) put(128 + (i / 2) * 12 + (i % 2) * 4, paletteColors[i]);
    put(152,0x5ec0ee2b);
    return file;
}

void externalImageChecks(IDirect3DDevice9* d, const std::string& root, unsigned& checks) {
    const auto dir = root + "/EnbSeries/", images = dir + "Images";
    const auto main = dir + "enbeffect.fx", post = dir + "enbeffectpostpass.fx", file = images + "/Palette.PNG";
    expect(!mkdir(images.c_str(), 0700), "palette folder");
    writeFile(root + "/enbseries.ini", "[EFFECT]\nEnableBloom=false\nEnableDepthOfField=false\nEnableEffect=true\n");
    const std::string png(reinterpret_cast<const char*>(palettePng), sizeof palettePng);
    writeFile(file, png);
    writeFile(main, paletteEffect("images\\palette.png"));
    writeFile(post, paletteEffect("Images/PALETTE.PNG"));
    Frame f;
    makeFrame(d, f, 32, 16);
    EnbRuntime runtime;
    std::string log;
    auto load = [&]() { log.clear(); return runtime.load(d, root.c_str(), enb_compile_d3d9, log); };
    auto checkPalette = [&]() {
        TRY_FRAME(runtime.run(d, f.scene.get(), f.output.get(), 3));
        check(d, f, [](DWORD src, int* want) {
            unsigned q = 0;
            while (q < 4 && quadrantColors[q] != src) ++q;
            expect(q < 4, "source quadrant");
            for (int c = 0; c < 4; ++c) want[c] = channel(paletteColors[q], c);
        }, 0, "external image matches every RGBA texel");
    };
    expect(load() && runtime.effectsLoaded() == 2, "two effects bind one case-insensitive PNG");
    checkPalette();
    ++checks;
    expect(!unlink(file.c_str()), "remove source after load");
    checkPalette();
    expect(!load() && !runtime.effectsLoaded(), "reload must not reuse deleted assets");
    ++checks;

    writeFile(post, effectA);
    writeFile(file, png);
    for (const auto& path : {std::string("../Images/Palette.PNG"), std::string("/Images/Palette.PNG"),
                             std::string("C:/Images/Palette.PNG")}) {
        writeFile(main, paletteEffect(path));
        expect(load() && runtime.effectsLoaded() == 1 && log.find("unavailable image") != log.npos, "refuse outside path per stage");
        TRY_FRAME(runtime.run(d, f.scene.get(), f.output.get(), 3));
        originalDestination(d, f, "working stage after a refused asset");
    }
    ++checks;
    const auto alias = images + "/palette.png";
    writeFile(alias, png);
    writeFile(main, paletteEffect("Images/Palette.PNG"));
    expect(load() && runtime.effectsLoaded() == 1, "ambiguous case must not choose a file");
    expect(!unlink(alias.c_str()), "remove case alias");
    const auto link = images + "/alias.png";
    expect(!symlink("Palette.PNG", link.c_str()), "create asset symlink");
    writeFile(main, paletteEffect("Images/alias.png"));
    expect(load() && runtime.effectsLoaded() == 1, "reject a symlinked palette");
    expect(!unlink(link.c_str()), "remove symlink");
    ++checks;
    const std::string longName = std::string(59, 'p') + ".png";
    writeFile(dir + longName, png);
    writeFile(main, paletteEffect(longName + "suffix.png"));
    expect(load() && runtime.effectsLoaded() == 1 && log.find("invalid image path") != log.npos, "never load a truncated filename");
    expect(!unlink((dir + longName).c_str()), "remove long name");
    ++checks;
    writeFile(main, paletteEffect("Images/Palette.PNG"));
    writeFile(file, png.substr(0, 35));
    expect(load() && runtime.effectsLoaded() == 1, "truncated raster disables only its stage");
    ++checks;
    writeFile(main, "texture2D Unused < string ResourceName=\"absent.png\"; >;\n" + std::string(effectA));
    expect(load() && runtime.effectsLoaded() == 2, "unused resource does not block compiled effects");
    TRY_FRAME(runtime.run(d, f.scene.get(), f.output.get(), 3));
    originalDestination(d, f, "unused annotation preserves frame");
    ++checks;
    expect(!unlink(post.c_str()), "remove independent stage");
    const auto dds = images + "/Palette.DDS";
    const auto contents = twoMipDds();
    writeFile(dds, contents);
    writeFile(main, paletteEffect("Images/palette.dds"));
    expect(load() && runtime.effectsLoaded() == 1, "DDS binds");
    checkPalette();
    ++checks;
    writeFile(main, paletteEffect("Images/palette.dds", true));
    expect(load(), "DDS second mip sampler loads");
    TRY_FRAME(runtime.run(d, f.scene.get(), f.output.get(), 3));
    check(d, f, [](DWORD, int* want) { for (int c = 0; c < 4; ++c) want[c] = channel(0x5ec0ee2b, c); }, 0, "DDS mip 1");
    writeFile(dds, contents.substr(0, contents.size()-1));
    expect(!load(), "incomplete last DDS level is refused before draw");
    ++checks;
    const auto include = dir + "Actual.fxh";
    writeFile(include, effectA);
    writeFile(main, "#include \"actual.fxh\"\n");
    expect(load() && runtime.effectsLoaded() == 1, "include-only root supplies its technique");
    TRY_FRAME(runtime.run(d, f.scene.get(), f.output.get(), 3));
    originalDestination(d, f, "effect from include renders");
    ++checks;
    writeFile(include, "sampler2D D = sampler_state { Texture=<TextureDepth>; };\n"
                       "float4 PS(float2 uv:TEXCOORD0):COLOR {return tex2D(D,uv);}\n"
                       "technique T {pass P {PixelShader=compile ps_3_0 PS();}}\n");
    expect(load(), "depth requirement inside include loads");
    const auto skipped = runtime.run(d, f.scene.get(), f.output.get(), 3);
    expect(skipped.status == D3D_OK && !skipped.produced && !runtime.lastPlan().count, "include depth participates in the plan");
    ++checks;
    writeFile(main, "sampler2D Pal = sampler_state { Texture=<Palette>; };\n"
                    "struct V { float4 pos:POSITION; float4 tint:COLOR0; };\n"
                    "V VS(float3 p:POSITION,float2 uv:TEXCOORD0) { V v; v.pos=float4(p,1); v.tint=tex2Dlod(Pal,float4(uv,0,0)); return v;}\n"
                    "float4 PS(float4 c:COLOR0):COLOR {return c;}\n"
                    "technique T {pass P {VertexShader=compile vs_3_0 VS(); PixelShader=compile ps_3_0 PS();}}\n");
    expect(!load() && log.find("vertex texture sampling") != log.npos, "never sample a game-owned vertex texture");
    ++checks;
    writeFile(main, "float4 Timer; float EInteriorFactor; float4 ScreenSize;\n"
                    "float4 PS():COLOR {return float4(Timer.y*0.25,EInteriorFactor,ScreenSize.y*8,1);}\n"
                    "technique T {pass P {PixelShader=compile ps_3_0 PS();}}\n");
    expect(load(), "compiled frame constants load");
    for (int interior = 0; interior <= 1; ++interior) {
        runtime.setGameState({12.0f, interior, float(1 + 2 * interior), 0, 0, 85.0f});
        TRY_FRAME(runtime.run(d, f.scene.get(), f.output.get(), 3));
        check(d, f, [interior](DWORD, int* want) {
            want[0] = 255; want[1] = interior ? 191 : 64; want[2] = 255 * interior; want[3] = 64;
        }, 0, "live frame constants and width fallback");
    }
    ++checks;
    expect(!unlink(include.c_str()), "remove authored include");
    expect(!unlink(file.c_str()) && !unlink(dds.c_str()) && !rmdir(images.c_str()), "clean up authored image assets");
}

// A whole preset on disk: an ini with UI values, an include, a bloom stage that makes TextureBloom,
// a main effect that adds it, and a depth-of-field effect that only runs with a depth image.
void presetChecks(IDirect3DDevice9* d, unsigned& checks) {
    char templ[] = "/tmp/enbpresetXXXXXX";
    expect(mkdtemp(templ) != nullptr, "temporary preset folder");
    const std::string root = templ;
    expect(!mkdir((root + "/EnbSeries").c_str(), 0700), "preset subfolder");
    writeFile(root + "/enbseries.ini", "[EFFECT]\nEnableBloom=true\nEnableDepthOfField=true\nBloom Amount=2.0\nTint=1.0, 0.5, 1.0, 1.0\n");
    writeFile(root + "/EnbSeries/COMMON.FXH",
              "sampler2D S = sampler_state { Texture = <TextureColor>; MinFilter = Point; MagFilter = Point; };\n"
              "struct VS_OUT { float4 pos : POSITION; float2 uv : TEXCOORD0; };\n"
              "VS_OUT VS(float3 p : POSITION, float2 uv : TEXCOORD0) { VS_OUT o; o.pos = float4(p, 1); o.uv = uv; return o; }\n");
    writeFile(root + "/EnbSeries/enbbloom.fx",
              "#include \"common.fxh\"\nfloat4 PS(VS_OUT i) : COLOR { return tex2D(S, i.uv) * 0.25; }\n"
              "technique T { pass P { VertexShader = compile vs_3_0 VS(); PixelShader = compile ps_3_0 PS(); } }\n");
    writeFile(root + "/EnbSeries/enbeffect.fx",
              "#include \"common.fxh\"\nsampler2D B = sampler_state { Texture = <TextureBloom>; MinFilter = Point; MagFilter = Point; };\n"
              "float BloomAmount <string UIName=\"Bloom Amount\"; float UIMin=0.0; float UIMax=4.0;> = 1.0;\n"
              "float4 Tint <string UIName=\"Tint\";> = {1,1,1,1};\n"
              "float4 PS(VS_OUT i) : COLOR { float4 c = tex2D(S, i.uv); float4 b = tex2D(B, i.uv); return float4(c.rgb * Tint.rgb + b.rgb * BloomAmount, c.a); }\n"
              "technique T { pass P { VertexShader = compile vs_3_0 VS(); PixelShader = compile ps_3_0 PS(); } }\n");
    writeFile(root + "/EnbSeries/enbdepthoffield.fx",
              "#include \"common.fxh\"\nsampler2D D = sampler_state { Texture = <TextureDepth>; MinFilter = Point; MagFilter = Point; };\n"
              "float4 PS(VS_OUT i) : COLOR { return tex2D(S, i.uv) * 0.5 + tex2D(D, i.uv) * 0; }\n"
              "technique T { pass P { VertexShader = compile vs_3_0 VS(); PixelShader = compile ps_3_0 PS(); } }\n");
    EnbRuntime runtime;
    std::string log;
    expect(runtime.load(d, root.c_str(), enb_compile_d3d9, log), "preset loads");
    expect(runtime.effectsLoaded() == 3, "three effects loaded");
    Frame f;
    makeFrame(d, f, 32, 16);
    runtime.setGameState({13.0f, 0, 1.0f, 32, 16, 85.0f});
    // Quality 3, no depth image: bloom at full resolution, then the main effect; depth of field is skipped.
    TRY_FRAME(runtime.run(d, f.scene.get(), f.output.get(), 3));
    expect(runtime.lastPlan().count == 2 && runtime.lastPlan().steps[0].effect == ENB_EFFECT_BLOOM, "plan without depth");
    auto full = [&](DWORD src, int* want) {
        want[0] = channel(src, 0);
        const float tint[3] = {1.0f, 0.5f, 1.0f};
        for (int c = 1; c < 4; ++c) want[c] = clamp255((channel(src, c) * tint[c - 1] + channel(src, c) * 0.25f * 2.0f));
    };
    check(d, f, full, 3, "whole preset: bloom image and ini values");
    ++checks;
    // Quality 1 runs the bloom stage at a quarter of the resolution; the uniform quadrants keep the same colours.
    TRY(d->ColorFill(f.output.get(), nullptr, 0xff00ff00));
    TRY_FRAME(runtime.run(d, f.scene.get(), f.output.get(), 1));
    expect(runtime.lastPlan().steps[0].scale_div == 4, "quarter resolution at quality 1");
    check(d, f, full, 3, "whole preset at quality 1");
    ++checks;
    // Quality 0 drops the bloom stage; the main effect still runs with a black bloom image.
    TRY(d->ColorFill(f.output.get(), nullptr, 0xff00ff00));
    TRY_FRAME(runtime.run(d, f.scene.get(), f.output.get(), 0));
    expect(runtime.lastPlan().count == 1, "only the main effect at quality 0");
    check(d, f, [&](DWORD src, int* want) {
        want[0] = channel(src, 0);
        const float tint[3] = {1.0f, 0.5f, 1.0f};
        for (int c = 1; c < 4; ++c) want[c] = clamp255(channel(src, c) * tint[c - 1]);
    }, 3, "whole preset at quality 0");
    ++checks;
    // With a depth image, depth of field joins the chain before the main effect.
    Ptr<IDirect3DTexture9> depth;
    TRY(d->CreateTexture(32, 16, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, depth.put(), nullptr));
    runtime.setDepth(depth.get());
    TRY(d->ColorFill(f.output.get(), nullptr, 0xff00ff00));
    TRY_FRAME(runtime.run(d, f.scene.get(), f.output.get(), 3));
    expect(runtime.lastPlan().count == 3 && runtime.lastPlan().needs_depth, "plan with depth");
    check(d, f, [&](DWORD src, int* want) {
        want[0] = clamp255(channel(src, 0) * 0.5f);
        const float tint[3] = {1.0f, 0.5f, 1.0f};
        for (int c = 1; c < 4; ++c) {
            const float half = channel(src, c) * 0.5f;     // depth of field first, then bloom of the original and tint
            want[c] = clamp255(half * tint[c - 1] + channel(src, c) * 0.25f * 2.0f);
        }
    }, 3, "chain with depth of field");
    ++checks;
    // A broken effect is switched off on its own and named; the rest of the preset still runs.
    writeFile(root + "/EnbSeries/enbbloom.fx", "float4 PS() : COLOR { return nothing; }\ntechnique T { pass P { PixelShader = compile ps_2_0 PS(); } }\n");
    EnbRuntime partial;
    log.clear();
    expect(partial.load(d, root.c_str(), enb_compile_d3d9, log) && partial.effectsLoaded() == 2, "partial preset loads");
    expect(log.find("enbbloom.fx: switched off") != std::string::npos, "the broken effect is named");
    ++checks;
    // A missing include is reported and that effect is off.
    writeFile(root + "/EnbSeries/enbbloom.fx", "#include \"absent.fxh\"\ntechnique T { pass P { } }\n");
    log.clear();
    EnbRuntime missing;
    expect(missing.load(d, root.c_str(), enb_compile_d3d9, log) && log.find("include not found: absent.fxh") != std::string::npos, "missing include reported");
    ++checks;
    frameOutputChecks(d, root, checks);
    externalImageChecks(d, root, checks);
    unlink((root + "/EnbSeries/enbbloom.fx").c_str());
    unlink((root + "/EnbSeries/enbeffect.fx").c_str());
    unlink((root + "/EnbSeries/enbdepthoffield.fx").c_str());
    unlink((root + "/EnbSeries/COMMON.FXH").c_str());
    unlink((root + "/enbseries.ini").c_str());
    rmdir((root + "/EnbSeries").c_str());
    rmdir(root.c_str());
}

int run() {
    SDL_SetMainReady();
    expect(!SDL_Init(SDL_INIT_VIDEO) && !SDL_Vulkan_LoadLibrary(nullptr), "SDL");
    SDL_Window* window = SDL_CreateWindow("enb", 0, 0, 64, 48, SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN);
    expect(window != nullptr, "window");
    unsigned checks = 0;
    {   // the device and API are released before SDL unloads Vulkan
    Ptr<IDirect3D9> api;
    *api.put() = Direct3DCreate9(D3D_SDK_VERSION);
    expect(api.get() != nullptr, "Direct3DCreate9");
    D3DPRESENT_PARAMETERS pp{};
    pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.hDeviceWindow = reinterpret_cast<HWND>(window);
    pp.BackBufferWidth = 64; pp.BackBufferHeight = 48; pp.BackBufferFormat = D3DFMT_A8R8G8B8;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    Ptr<IDirect3DDevice9> device;
    TRY(api->CreateDevice(0, D3DDEVTYPE_HAL, pp.hDeviceWindow, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, device.put()));
    IDirect3DDevice9* d = device.get();

    // 1. One pixel-shader pass with a constant, no vertex shader.
    {
        EnbEffectExec exec;
        std::string log;
        expect(lowerAndLoad(d, exec, effectA, log), "effect A loads");
        expect(exec.techniqueCount() == 1 && exec.passCount(0) == 1, "effect A structure");
        Frame f;
        makeFrame(d, f, 32, 16);
        const float tint[4] = {0.5f, 1.0f, 0.25f, 1.0f};   // r,g,b,a
        exec.setConstant("Tint", tint, 4);
        TRY_FRAME(exec.run(d, f.scene.get(), f.output.get(), {}));
        check(d, f, [&](DWORD src, int* want) {
            want[0] = clamp255(channel(src, 0) * 1.0f);
            want[1] = clamp255(channel(src, 1) * 0.5f);
            want[2] = clamp255(channel(src, 2) * 1.0f);
            want[3] = clamp255(channel(src, 3) * 0.25f);
        }, 2, "single pass with constant");
        ++checks;
        // The same effect with another value: constants are applied per run.
        const float tint2[4] = {1.0f, 0.5f, 1.0f, 0.5f};
        exec.setConstant("Tint", tint2, 4);
        TRY(d->ColorFill(f.output.get(), nullptr, 0xff00ff00));
        TRY_FRAME(exec.run(d, f.scene.get(), f.output.get(), {}));
        check(d, f, [&](DWORD src, int* want) {
            want[0] = clamp255(channel(src, 0) * 0.5f);
            want[1] = clamp255(channel(src, 1) * 1.0f);
            want[2] = clamp255(channel(src, 2) * 0.5f);
            want[3] = clamp255(channel(src, 3) * 1.0f);
        }, 2, "constant changed between runs");
        ++checks;
        expect(exec.drawCount() == 2, "one draw per run");
        // A multisampled or non-render-target output is refused.
        Ptr<IDirect3DSurface9> plain;
        TRY(d->CreateOffscreenPlainSurface(32, 16, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, plain.put(), nullptr));
        expect(failedWithoutFrame(exec.run(d, f.scene.get(), plain.get(), {})), "non render target refused");
    }

    // 2. Two passes with a vertex shader, at full and at half intermediate resolution, and the one-pass technique.
    {
        EnbEffectExec exec;
        std::string log;
        expect(lowerAndLoad(d, exec, effectB, log), "effect B loads");
        expect(exec.techniqueCount() == 2 && exec.passCount(0) == 2 && exec.passCount(1) == 1, "effect B structure");
        const float add[4] = {0.1f, 0.2f, 0.3f, 0};
        exec.setConstant("Add", add, 4);
        auto both = [&](DWORD src, int* want) {
            want[0] = channel(src, 0);
            for (int c = 1; c < 4; ++c) want[c] = clamp255(((255 - channel(src, c)) / 255.0f * 0.5f + add[c - 1]) * 255.0f);
        };
        for (unsigned scale : {1u, 2u}) {
            Frame f;
            makeFrame(d, f, 32, 16);
            EnbEffectExec::Options options;
            options.scaleDiv = scale;
            TRY_FRAME(exec.run(d, f.scene.get(), f.output.get(), options));
            check(d, f, both, 2, scale == 1 ? "two passes at full resolution" : "two passes, half-resolution intermediate");
            ++checks;
        }
        Frame f;
        makeFrame(d, f, 32, 16);
        EnbEffectExec::Options one;
        one.technique = 1;
        TRY_FRAME(exec.run(d, f.scene.get(), f.output.get(), one));
        check(d, f, [&](DWORD src, int* want) {
            want[0] = channel(src, 0);
            for (int c = 1; c < 4; ++c) want[c] = 255 - channel(src, c);
        }, 2, "second technique");
        ++checks;
        one.technique = 5;
        expect(failedWithoutFrame(exec.run(d, f.scene.get(), f.output.get(), one)), "unknown technique refused");
    }

    // 2b. A pass that writes a named intermediate image which a later pass samples; unknown names are refused.
    {
        EnbEffectExec exec;
        std::string log;
        expect(lowerAndLoad(d, exec, effectNamedTarget, log), "named target effect loads");
        Frame f;
        makeFrame(d, f, 32, 16);
        TRY_FRAME(exec.run(d, f.scene.get(), f.output.get(), {}));
        check(d, f, [&](DWORD src, int* want) {
            want[0] = clamp255(channel(src, 0) * 0.5f);   // the first pass halves alpha too
            for (int c = 1; c < 4; ++c) want[c] = clamp255(channel(src, c) * 0.5f + 25.5f);
        }, 3, "named render target");
        ++checks;
        EnbEffectExec namedOnly;
        expect(lowerAndLoad(d, namedOnly, effectNamedOnly, log), "named-only effect loads");
        expect(!namedOnly.targetsOutput(0), "named-only planned target");
        TRY(d->ColorFill(f.output.get(), nullptr, 0xff00ff00));
        const auto result = namedOnly.run(d, f.scene.get(), f.output.get(), {});
        expect(result.status == D3D_OK && !result.produced && namedOnly.drawCount() == 1, "private named draw is not a frame");
        unchangedDestination(d, f, "named-only effect preserves output");
        ++checks;
        EnbEffectExec bad;
        expect(lowerAndLoad(d, bad, effectBadTarget, log), "bad target effect loads");
        expect(failedWithoutFrame(bad.run(d, f.scene.get(), f.output.get(), {})), "unknown render target name refused");
        ++checks;
    }

    // 3. The game's own state survives every run, including a refused one; a scene in progress refuses the pass.
    passRasterChecks(d, checks);
    {
        EnbEffectExec exec;
        std::string log;
        expect(lowerAndLoad(d, exec, effectA, log), "effect A loads again");
        Frame f;
        makeFrame(d, f, 32, 16);
        GameState game(d);
        game.verify(d);
        TRY_FRAME(exec.run(d, f.scene.get(), f.output.get(), {}));
        game.verify(d);
        TRY(d->BeginScene());
        expect(failedWithoutFrame(exec.run(d, f.scene.get(), f.output.get(), {})), "scene in progress refused");
        TRY(d->EndScene());
        game.verify(d);
        ++checks;
        // A missing image is an error, not a black frame, and the state is still restored.
        EnbEffectExec missing;
        expect(lowerAndLoad(d, missing, effectNeedsBloom, log), "bloom effect loads");
        const EnbRenderResult absent = missing.run(d, f.scene.get(), f.output.get(), {});
        expect(absent.status == D3DERR_NOTFOUND && !absent.produced, "missing image reported");
        game.verify(d);
        Ptr<IDirect3DTexture9> bloom;
        TRY(d->CreateTexture(32, 16, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, bloom.put(), nullptr));
        Ptr<IDirect3DSurface9> bloomSurface;
        TRY(bloom->GetSurfaceLevel(0, bloomSurface.put()));
        TRY(d->ColorFill(bloomSurface.get(), nullptr, 0x00101010));
        missing.setImage("TextureBloom", bloom.get());
        TRY_FRAME(missing.run(d, f.scene.get(), f.output.get(), {}));
        check(d, f, [&](DWORD src, int* want) {
            for (int c = 0; c < 4; ++c) want[c] = clamp255(channel(src, c) + (c == 0 ? 0 : 16));
        }, 3, "second image bound by name");
        game.verify(d);
        ++checks;
    }

    // 4. A shader that does not compile is reported with its message and nothing is kept.
    {
        EnbEffectExec exec;
        std::string log;
        expect(!lowerAndLoad(d, exec, "float4 PS(float2 uv : TEXCOORD0) : COLOR { return notDeclared; }\n"
                                     "technique T { pass P { PixelShader = compile ps_2_0 PS(); } }\n", log), "broken effect refused");
        expect(!log.empty() && exec.techniqueCount() == 0, "log text and no kept state");
        Frame f;
        makeFrame(d, f, 8, 8);
        expect(failedWithoutFrame(exec.run(d, f.scene.get(), f.output.get(), {})), "unloaded effect refused");
        EnbEffectExec none;
        expect(!lowerAndLoad(d, none, "float4 PS() : COLOR { return 1; }\n", log) || none.techniqueCount() == 0, "no technique");
        ++checks;
    }

    presetChecks(d, checks);

    // 5. Releasing for a device reset drops the objects; a new load works.
    {
        EnbEffectExec exec;
        std::string log;
        expect(lowerAndLoad(d, exec, effectA, log), "load before release");
        exec.release();
        expect(exec.techniqueCount() == 0, "release drops techniques");
        expect(lowerAndLoad(d, exec, effectA, log), "load after release");
        ++checks;
    }
    }
    std::printf("Verified %u ENB effect checks\n", checks);
    std::fflush(stdout);
    SDL_DestroyWindow(window);
    SDL_Vulkan_UnloadLibrary();
    SDL_Quit();
    return 0;
}
} // namespace

int main() {
    try { return run(); }
    catch (const std::exception& e) { std::fprintf(stderr, "ENB effect test failed: %s\n", e.what()); return 1; }
}
