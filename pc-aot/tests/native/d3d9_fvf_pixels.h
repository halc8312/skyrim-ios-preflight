// SPDX-License-Identifier: GPL-3.0-only
// Included by the pinned-DXVK pixel fixture after its common D3D9 helpers.
extern "C" unsigned fvfLookups();

static void checkFvf(IDirect3D9* d3d, IDirect3DDevice9* device, D3DPRESENT_PARAMETERS params) {
    constexpr DWORD base = D3DFVF_XYZRHW | D3DFVF_DIFFUSE;
    constexpr DWORD extra = base | D3DFVF_PSIZE;
    constexpr unsigned width = 64, height = 16;
    auto checkCode = [&](DWORD expected) {
        DWORD actual = ~0u;
        CHECK(device->GetFVF(&actual));
        EXPECT(actual == expected);
    };
    CHECK(device->SetPixelShader(nullptr));
    CHECK(device->SetFVF(base));
    PostFXRef<IDirect3DVertexDeclaration9> local, custom;
    CHECK(device->GetVertexDeclaration(local.put()));
    D3DVERTEXELEMENT9 elements[MAXD3DDECLLENGTH + 1]{};
    UINT count = MAXD3DDECLLENGTH + 1;
    CHECK(local->GetDeclaration(elements, &count));
    CHECK(device->CreateVertexDeclaration(elements, custom.put()));
    CHECK(device->SetVertexDeclaration(custom.get()));
    checkCode(0); // Same layout, but an explicit declaration has its own identity.
    CHECK(device->SetFVF(0));
    checkCode(0);
    CHECK(device->SetFVF(base));

    // The pinned DXVK accepts another device's declaration. A matching FVF
    // must still install the canonical declaration for the receiving device.
    PostFXRef<IDirect3DDevice9> other;
    CHECK(d3d->CreateDevice(0, D3DDEVTYPE_HAL, params.hDeviceWindow,
          D3DCREATE_HARDWARE_VERTEXPROCESSING, &params, other.put()));
    PostFXRef<IDirect3DVertexDeclaration9> foreign, rebound;
    CHECK(other->SetFVF(base));
    CHECK(other->GetVertexDeclaration(foreign.put()));
    CHECK(device->SetVertexDeclaration(foreign.get()));
    CHECK(device->SetFVF(base));
    CHECK(device->GetVertexDeclaration(rebound.put()));
    EXPECT(rebound.get() == local.get() && rebound.get() != foreign.get());

    PostFXRef<IDirect3DStateBlock9> block;
    CHECK(device->BeginStateBlock());
    CHECK(device->SetFVF(base)); // Even a live hit must be captured.
    CHECK(device->EndStateBlock(block.put()));
    CHECK(device->SetFVF(extra));
    CHECK(block->Apply());
    checkCode(base);
    CHECK(device->SetFVF(extra));
    CHECK(block->Capture());
    CHECK(device->SetVertexDeclaration(nullptr));
    CHECK(block->Apply());
    checkCode(extra);

    PostFXRef<IDirect3DSurface9> target, output;
    CHECK(device->GetRenderTarget(0, target.put()));
    CHECK(device->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1, 0));
    const DWORD red = 0xffff0000, green = 0xff00ff00;
    struct Vertex { float x, y, z, rhw; DWORD first, second; };
    const Vertex quad[] = {{-.5f,-.5f,0,1,red,green},{width-.5f,-.5f,0,1,red,green},
                           {-.5f,height-.5f,0,1,red,green},{width-.5f,height-.5f,0,1,red,green}};
    const unsigned before = fvfLookups();
    CHECK(device->BeginScene());
    for (unsigned x = 0; x < width; ++x) {
        const DWORD fvf = (x / 8) % 2 ? extra : base;
        CHECK(device->SetFVF(fvf));
        checkCode(fvf);
        RECT strip{LONG(x), 0, LONG(x + 1), LONG(height)};
        CHECK(device->SetScissorRect(&strip));
        CHECK(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(Vertex)));
    }
    CHECK(device->EndScene());
    CHECK(device->CreateOffscreenPlainSurface(width, height, D3DFMT_A8R8G8B8,
                                               D3DPOOL_SYSTEMMEM, output.put(), nullptr));
    CHECK(device->GetRenderTargetData(target.get(), output.get()));
    D3DLOCKED_RECT locked{};
    CHECK(output->LockRect(&locked, nullptr, D3DLOCK_READONLY));
    for (unsigned y = 0; y < height; ++y) {
        const auto* row = reinterpret_cast<const DWORD*>(static_cast<const char*>(locked.pBits) + y*locked.Pitch);
        for (unsigned x = 0; x < width; ++x)
            EXPECT(row[x] == ((x / 8) % 2 ? green : red));
    }
    CHECK(output->UnlockRect());
    std::printf("fvf_lookups=%u fvf_pixels=%u\n", fvfLookups() - before, width*height);
}
