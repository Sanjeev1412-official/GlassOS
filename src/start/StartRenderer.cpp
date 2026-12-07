#include "StartRenderer.h"

#include <d3dcompiler.h>
#include <d2d1helper.h>
#include <shobjidl.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

using Microsoft::WRL::ComPtr;

namespace lstart
{

namespace
{

// ---------------------------------------------------------------------------
// Glass shader. Same bevel/refraction/specular-rim model as the taskbar lens
// (RefractionEngine.cpp), plus a frosted blur (mip-chain taps), a saturation
// lift, a veil, and a soft shadow outside the slab.
// ---------------------------------------------------------------------------
constexpr char kShader[] = R"(
Texture2D    Snap : register(t0);
SamplerState Smp  : register(s0);

cbuffer P : register(b0)
{
    float4 Panel;      // slab x, y, w, h in window pixels
    float2 SnapSize;   // snapshot size in pixels
    float2 WinSize;    // window size in pixels
    float4 Misc;       // corner radius, bevel, refract scale, frost
    float4 Misc2;      // dark, blur lod, rimTop, rimBottom
    float2 SnapOrigin; // window top-left inside the snapshot
    float2 Pad2;
    float4 Blob;       // source blob: centre x, y, half w, half h (window pixels)
    float4 Blob2;      // on, smooth-union k, blob corner radius, mask top y (window px)
};

struct VSOut { float4 Pos : SV_Position; float2 UV : TEXCOORD0; };

VSOut VSMain(uint id : SV_VertexID)
{
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.UV = uv;
    o.Pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}

float sdRoundedBox(float2 p, float2 b, float r)
{
    float2 q = abs(p) - b + r;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
}

float2 calcNormal(float2 p, float2 b, float r)
{
    const float e = 1.0;
    float dx = sdRoundedBox(p + float2(e, 0.0), b, r) - sdRoundedBox(p - float2(e, 0.0), b, r);
    float dy = sdRoundedBox(p + float2(0.0, e), b, r) - sdRoundedBox(p - float2(0.0, e), b, r);
    float2 g = float2(dx, dy);
    float len = length(g);
    return (len > 1e-4) ? (g / len) : float2(0.0, 0.0);
}

// Scene distance: slab, optionally smooth-unioned with the Start-button blob (metaball neck)
float Scene(float2 pw)
{
    float2 hs = Panel.zw * 0.5;
    float  r  = min(Misc.x, min(hs.x, hs.y));
    float  d1 = sdRoundedBox(pw - (Panel.xy + hs), hs, r);
    if (Blob2.x < 0.5)
    {
        return d1;
    }
    float d2 = sdRoundedBox(pw - Blob.xy, Blob.zw, Blob2.z);
    float k  = max(Blob2.y, 1e-3);
    float h  = saturate(0.5 + 0.5 * (d2 - d1) / k);
    return lerp(d2, d1, h) - k * h * (1.0 - h);
}

float2 sceneNormal(float2 pw)
{
    const float e = 1.0;
    float dx = Scene(pw + float2(e, 0.0)) - Scene(pw - float2(e, 0.0));
    float dy = Scene(pw + float2(0.0, e)) - Scene(pw - float2(0.0, e));
    float2 g = float2(dx, dy);
    float len = length(g);
    return (len > 1e-4) ? (g / len) : float2(0.0, 0.0);
}

float3 Fetch(float2 px, float lod)
{
    return Snap.SampleLevel(Smp, clamp(px / SnapSize, 0.001, 0.999), lod).rgb;
}

// 9 golden-spiral taps over a blurred mip: smooth frost without a separate blur pass
float3 Frost(float2 px, float radius, float lod)
{
    float3 acc = 0.0;
    [unroll] for (int i = 0; i < 9; ++i)
    {
        float a = i * 2.39996;
        float rr = sqrt((i + 0.5) / 9.0) * radius;
        acc += Fetch(px + float2(cos(a), sin(a)) * rr, lod);
    }
    return acc / 9.0;
}

float4 PSMain(VSOut input) : SV_Target
{
    float2 pw   = input.UV * WinSize;
    float2 hs = Panel.zw * 0.5;
    float2 p    = pw - (Panel.xy + hs);
    float  r    = min(Misc.x, min(hs.x, hs.y));
    bool   dark = Misc2.x > 0.5;

    float dist = Scene(pw);
    float cov  = saturate(0.5 - dist);
    // Below the taskbar pill's top edge the real pill is already there: draw nothing, so the drop grows out of it
    float  keep = (Blob2.x > 0.5) ? saturate(Blob2.w - pw.y + 0.5) : 1.0;

    // Soft shadow outside the slab, nudged downward
    float shPad = 28.0 * Pad2.x;   // fixed shadow size, independent of where the slab is mid-morph
    float sd = Scene(pw - float2(0.0, shPad * 0.30));
    float sh = exp(-pow(max(sd, 0.0) / (shPad * 0.55), 2.0)) * (dark ? 0.42 : 0.22);

    if (cov <= 0.0)
    {
        return float4(0.0, 0.0, 0.0, sh) * keep;
    }

    float bevel = max(min(Misc.y, min(hs.x, hs.y) * 0.7), 1.0);
    float x     = clamp(-dist / bevel, 0.02, 1.0);
    float edgeT = 1.0 - saturate(-dist / bevel);
    float2 n    = sceneNormal(pw);

    // Curved liquid glass lens: strong meniscus refraction at the bevel + subtle convex magnification
    float  bend = pow(1.0 - x, 2.3) * min(Misc.z, bevel * 0.95);
    float2 magnify = -clamp(p, -hs.y, hs.y) * 0.038;
    float2 off  = -n * bend + magnify;
    float2 base = SnapOrigin + pw;

    // Crisp optical refraction at the rim, smooth silky frost in the body
    float body = smoothstep(0.0, 0.68, x);
    float blurLod = lerp(0.55, 2.75, body);
    float blurRad = lerp(0.04, 0.25, body) * Misc.z;
    float disp = lerp(0.006, 0.036, pow(edgeT, 1.5));
    float3 col;
    col.r = Frost(base + off * (1.0 - disp), blurRad, blurLod).r;
    col.g = Frost(base + off,                blurRad, blurLod).g;
    col.b = Frost(base + off * (1.0 + disp), blurRad, blurLod).b;

    // Subtle vibrancy boost so refracted colours look luminous through clear glass
    float colLuma = dot(col, float3(0.2126, 0.7152, 0.0722));
    col = lerp(colLuma.xxx, col, 1.22);

    float3 tint = float3(248.0, 251.0, 255.0) / 255.0;
    col = lerp(col, tint, Misc.w);

    // Specular rim + inner bevel catchlight + top-left liquid gloss
    float lit   = pow(abs(dot(n, float2(-0.707, -0.707))), 2.6);
    float scale = Pad2.x;                  // display scale (rim thickness), independent of lens size
    float depth = -dist;
    float u = (depth - 1.2 * scale) / (1.05 * scale);
    float edgeLine = exp(-u * u);
    float glow = pow(edgeT, 3.2);

    col += edgeLine * (0.14 + 0.72 * lit);            // crisp Fresnel specular rim
    col += glow * (0.025 + 0.20 * lit);               // sculpted glass edge glow

    // Secondary inner caustic band + diagonal liquid gloss across the glass face
    float pool = exp(-pow((depth - 7.5 * scale) / (4.5 * scale), 2.0));
    col += pool * (0.09 * lit + 0.025);
    float vy = saturate((pw.y - Panel.y) / Panel.w);
    float vx = saturate((pw.x - Panel.x) / Panel.z);
    float gloss = pow(saturate(1.0 - (vy * 0.85 + vx * 0.25)), 2.2);
    col += gloss * 0.045;

    float a = cov + sh * (1.0 - cov);
    return float4(saturate(col) * cov, a) * keep;
}
)";

struct alignas(16) CB
{
    float panel[4];
    float snapSize[2];
    float winSize[2];
    float misc[4];
    float misc2[4];
    float snapOrigin[2];
    float pad2[2];
    float blob[4];
    float blob2[4];
};

D2D1_COLOR_F Rgb(int r, int g, int b, float a = 1.0f)
{
    return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, a);
}

D2D1_COLOR_F Lighten(D2D1_COLOR_F c, float t)
{
    return D2D1::ColorF(c.r + (1 - c.r) * t, c.g + (1 - c.g) * t, c.b + (1 - c.b) * t, c.a);
}

struct PalS
{
    D2D1_COLOR_F text, muted, card, cardHover, edge, veil, track, popup;
    D2D1_COLOR_F salmon, lav, mint, amber, white;
};

PalS MakePal(bool /*dark*/)
{
    PalS p;
    p.salmon = Rgb(255, 128, 112);
    p.lav    = Rgb(160, 138, 245);
    p.mint   = Rgb(96, 212, 152);
    p.amber  = Rgb(255, 184, 96);
    p.white  = Rgb(255, 255, 255);
    p.text      = Rgb(255, 255, 255);
    p.muted     = Rgb(255, 255, 255, 0.88f);
    p.card      = Rgb(255, 255, 255, 0.14f);
    p.cardHover = Rgb(255, 255, 255, 0.24f);
    p.edge      = Rgb(255, 255, 255, 0.42f);
    p.veil      = Rgb(255, 255, 255, 0.08f);
    p.track     = Rgb(255, 255, 255, 0.18f);
    p.popup     = Rgb(255, 255, 255, 0.26f);
    return p;
}

D2D1_COLOR_F TintColor(const PalS& p, int tint)
{
    switch (tint)
    {
    case 0: return p.lav;
    case 1: return p.mint;
    case 3: return p.salmon;
    default: return Rgb(150, 160, 180);
    }
}

SYSTEMTIME AddDays(const SYSTEMTIME& st, int days)
{
    FILETIME ft{};
    SystemTimeToFileTime(&st, &ft);
    ULARGE_INTEGER u{};
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    u.QuadPart = static_cast<ULONGLONG>(static_cast<LONGLONG>(u.QuadPart) + static_cast<LONGLONG>(days) * 864000000000LL);
    ft.dwLowDateTime = u.LowPart;
    ft.dwHighDateTime = u.HighPart;
    SYSTEMTIME out{};
    FileTimeToSystemTime(&ft, &out);
    return out;
}

D2D1_RECT_F Rf(const R& r) { return D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h); }

} // namespace

// ---------------------------------------------------------------------------
bool Renderer::Init(HWND hwnd)
{
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0,
            D3D11_SDK_VERSION, &m_dev, nullptr, &m_ctx)))
    {
        return false;
    }

    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(m_dev.As(&m_dxgiDev)) || FAILED(m_dxgiDev->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&m_factory))))
    {
        return false;
    }

    if (FAILED(DCompositionCreateDevice(m_dxgiDev.Get(), IID_PPV_ARGS(&m_dcomp))) ||
        FAILED(m_dcomp->CreateTargetForHwnd(hwnd, TRUE, &m_target)) ||
        FAILED(m_dcomp->CreateVisual(&m_visual)) ||
        FAILED(m_target->SetRoot(m_visual.Get())))
    {
        return false;
    }
    m_visual.As(&m_visual3);  // optional: used for the fade, falls back to slide-only

    // Shaders
    ComPtr<ID3DBlob> vsBlob, psBlob, err;
    if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, nullptr, nullptr, nullptr, "VSMain", "vs_5_0", 0, 0, &vsBlob, &err)) ||
        FAILED(D3DCompile(kShader, sizeof(kShader) - 1, nullptr, nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &psBlob, &err)))
    {
        if (err)
        {
            OutputDebugStringA(static_cast<const char*>(err->GetBufferPointer()));
        }
        return false;
    }
    if (FAILED(m_dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs)) ||
        FAILED(m_dev->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps)))
    {
        return false;
    }

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(CB);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(m_dev->CreateBuffer(&bd, nullptr, &m_cb)))
    {
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    m_dev->CreateSamplerState(&sd, &m_sampler);

    // Direct2D / DirectWrite / WIC
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&m_d2d))) ||
        FAILED(m_d2d->CreateDevice(m_dxgiDev.Get(), &m_d2dDev)) ||
        FAILED(m_d2dDev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &m_dc)) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(m_dw.GetAddressOf()))) ||
        FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&m_wic))))
    {
        return false;
    }
    m_dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    m_dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &m_brush);
    const D2D1_STROKE_STYLE_PROPERTIES capProps = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
    m_d2d->CreateStrokeStyle(capProps, nullptr, 0, &m_roundCap);

    auto makeFmt = [&](const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight, ComPtr<IDWriteTextFormat>& out)
    {
        m_dw->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            size, L"en-us", &out);
        if (out)
        {
            out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
    };
    makeFmt(L"Segoe UI Variable Display", 22.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, m_fTitle);
    makeFmt(L"Segoe UI Variable Text", 14.0f, DWRITE_FONT_WEIGHT_REGULAR, m_fBody);
    makeFmt(L"Segoe UI Variable Text", 14.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, m_fSemi);
    makeFmt(L"Segoe UI Variable Text", 12.5f, DWRITE_FONT_WEIGHT_REGULAR, m_fSmall);
    makeFmt(L"Segoe UI Variable Display", 38.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, m_fBig);

    if (HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(201), RT_RCDATA))
    {
        if (HGLOBAL hMem = LoadResource(nullptr, res))
        {
            const DWORD sz = SizeofResource(nullptr, res);
            const void* data = LockResource(hMem);
            ComPtr<IWICStream> stream;
            ComPtr<IWICBitmapDecoder> dec;
            ComPtr<IWICBitmapFrameDecode> frame;
            ComPtr<IWICFormatConverter> conv;
            if (data && sz > 0 &&
                SUCCEEDED(m_wic->CreateStream(&stream)) &&
                SUCCEEDED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<void*>(data)), sz)) &&
                SUCCEEDED(m_wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &dec)) &&
                SUCCEEDED(dec->GetFrame(0, &frame)) &&
                SUCCEEDED(m_wic->CreateFormatConverter(&conv)) &&
                SUCCEEDED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            {
                m_dc->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &m_logoBmp);
            }
        }
    }

    if (m_fBody && SUCCEEDED(m_dw->CreateEllipsisTrimmingSign(m_fBody.Get(), &m_ellipsis)))
    {
        const DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        for (IDWriteTextFormat* f : { m_fTitle.Get(), m_fBody.Get(), m_fSemi.Get(), m_fSmall.Get() })
        {
            if (f)
            {
                f->SetTrimming(&trim, m_ellipsis.Get());
            }
        }
    }
    return true;
}

bool Renderer::Resize(UINT physW, UINT physH, float scale)
{
    m_scale = scale;
    if (physW == m_w && physH == m_h && m_swap)
    {
        return true;
    }
    m_w = physW;
    m_h = physH;

    if (!m_swap)
    {
        DXGI_SWAP_CHAIN_DESC1 d{};
        d.Width = m_w;
        d.Height = m_h;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 2;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        if (FAILED(m_factory->CreateSwapChainForComposition(m_dev.Get(), &d, nullptr, &m_swap)))
        {
            return false;
        }
        m_visual->SetContent(m_swap.Get());
        m_dcomp->Commit();
        return true;
    }
    return SUCCEEDED(m_swap->ResizeBuffers(2, m_w, m_h, DXGI_FORMAT_B8G8R8A8_UNORM, 0));
}

bool Renderer::SetSnapshot(const void* bgra, UINT w, UINT h)
{
    if (!m_snapTex || w != m_snapW || h != m_snapH)
    {
        m_snapSrv.Reset();
        m_snapTex.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 0;  // full chain
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        if (FAILED(m_dev->CreateTexture2D(&td, nullptr, &m_snapTex)) ||
            FAILED(m_dev->CreateShaderResourceView(m_snapTex.Get(), nullptr, &m_snapSrv)))
        {
            m_snapTex.Reset();
            m_snapSrv.Reset();
            return false;
        }
        m_snapW = w;
        m_snapH = h;
    }
    m_ctx->UpdateSubresource(m_snapTex.Get(), 0, nullptr, bgra, w * 4, 0);
    m_ctx->GenerateMips(m_snapSrv.Get());

    if (bgra && w >= 4 && h >= 4)
    {
        const auto* px = static_cast<const uint8_t*>(bgra);
        double sum = 0.0;
        int cnt = 0;
        const UINT stepX = std::max<UINT>(1, w / 12);
        const UINT stepY = std::max<UINT>(1, h / 12);
        for (UINT y = stepY / 2; y < h; y += stepY)
        {
            for (UINT x = stepX / 2; x < w; x += stepX)
            {
                const uint8_t* p = px + (y * w + x) * 4;
                sum += 0.2126 * (p[2] / 255.0) + 0.7152 * (p[1] / 255.0) + 0.0722 * (p[0] / 255.0);
                ++cnt;
            }
        }
        m_snapLuma = cnt > 0 ? static_cast<float>(sum / cnt) : 0.0f;
    }
    return true;
}

void Renderer::SetVisual(float offsetY, float opacity)
{
    if (!m_visual)
    {
        return;
    }
    m_visual->SetOffsetY(offsetY);
    if (m_visual3)
    {
        m_visual3->SetOpacity(opacity);
    }
    m_dcomp->Commit();
}

void Renderer::Render(const Ui& ui, const Model& model, const GlassParams& glass, POINT origin, const MorphState& morph)
{
    if (!m_swap || !m_snapSrv)
    {
        return;
    }
    m_dark = glass.dark;

    ComPtr<ID3D11Texture2D> back;
    if (FAILED(m_swap->GetBuffer(0, IID_PPV_ARGS(&back))))
    {
        return;
    }
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(m_dev->CreateRenderTargetView(back.Get(), nullptr, &rtv)))
    {
        return;
    }

    const float px = morph.active ? morph.x : kPad;
    const float py = morph.active ? morph.y : kPad;
    const float pw = morph.active ? morph.w : kPanelW;
    const float ph = morph.active ? morph.h : kPanelH;
    const float pr = morph.active ? morph.radius : kRadius;
    const float uiAlpha = morph.active ? morph.uiAlpha : 1.0f;

    // ---- 1. glass ----
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(m_ctx->Map(m_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        auto* cb = static_cast<CB*>(mapped.pData);
        const float s = m_scale;
        cb->panel[0] = px * s;  cb->panel[1] = py * s;
        cb->panel[2] = pw * s;  cb->panel[3] = ph * s;
        cb->snapSize[0] = static_cast<float>(m_snapW); cb->snapSize[1] = static_cast<float>(m_snapH);
        cb->winSize[0] = static_cast<float>(m_w);      cb->winSize[1] = static_cast<float>(m_h);
        const float bevel = std::min(44.0f, std::min(pw, ph) * 0.48f);
        const float refract = std::min(26.0f, bevel * 0.72f);
        cb->misc[0] = pr * s; cb->misc[1] = bevel * s; cb->misc[2] = refract * s; cb->misc[3] = glass.frost;
        // registry read at most twice a second, not every frame
        static DWORD lightTheme = 0;
        static ULONGLONG lastThemeRead = 0;
        const ULONGLONG nowTick = GetTickCount64();
        if (lastThemeRead == 0 || nowTick - lastThemeRead > 500)
        {
            DWORD lsz = sizeof(lightTheme);
            RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &lightTheme, &lsz);
            lastThemeRead = nowTick;
        }
        cb->misc2[0] = glass.dark ? 1.0f : 0.0f; cb->misc2[1] = lightTheme ? 0.0f : 1.0f;
        cb->misc2[2] = glass.rimTop; cb->misc2[3] = glass.rimBottom;
        cb->snapOrigin[0] = static_cast<float>(origin.x); cb->snapOrigin[1] = static_cast<float>(origin.y);
        cb->pad2[0] = s; cb->pad2[1] = 0.0f;
        cb->blob[0] = morph.blobX * s;  cb->blob[1] = morph.blobY * s;
        cb->blob[2] = morph.blobHW * s; cb->blob[3] = morph.blobHH * s;
        cb->blob2[0] = (morph.active && morph.blobOn) ? 1.0f : 0.0f;
        cb->blob2[1] = morph.blobK * s;
        cb->blob2[2] = std::min(morph.blobR, std::min(morph.blobHW, morph.blobHH)) * s;
        cb->blob2[3] = morph.maskY * s;
        m_ctx->Unmap(m_cb.Get(), 0);
    }

    const float clear[4] = { 0, 0, 0, 0 };
    m_ctx->ClearRenderTargetView(rtv.Get(), clear);
    D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_w), static_cast<float>(m_h), 0.0f, 1.0f };
    m_ctx->RSSetViewports(1, &vp);
    m_ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_ctx->VSSetShader(m_vs.Get(), nullptr, 0);
    m_ctx->PSSetShader(m_ps.Get(), nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, m_cb.GetAddressOf());
    m_ctx->PSSetShaderResources(0, 1, m_snapSrv.GetAddressOf());
    m_ctx->PSSetSamplers(0, 1, m_sampler.GetAddressOf());
    m_ctx->Draw(3, 0);

    ID3D11ShaderResourceView* nullSrv[1] = { nullptr };
    m_ctx->PSSetShaderResources(0, 1, nullSrv);
    m_ctx->OMSetRenderTargets(0, nullptr, nullptr);

    // ---- 2. UI on top, Direct2D onto the same back buffer ----
    if (uiAlpha > 0.01f)
    {
        ComPtr<IDXGISurface> surface;
        ComPtr<ID2D1Bitmap1> target;
        if (SUCCEEDED(back.As(&surface)))
        {
            const float dpi = 96.0f * m_scale;
            const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
            if (SUCCEEDED(m_dc->CreateBitmapFromDxgiSurface(surface.Get(), &bp, &target)))
            {
                m_dc->SetDpi(dpi, dpi);
                m_dc->SetTarget(target.Get());
                m_dc->BeginDraw();
                const D2D1::Matrix3x2F baseXf = D2D1::Matrix3x2F::Translation(kPad, kPad);
                // content rides the slab: scaled/translated from the final layout into the current slab rect
                const D2D1::Matrix3x2F contentXf = morph.active
                    ? D2D1::Matrix3x2F::Scale(morph.w / kPanelW, morph.h / kPanelH) * D2D1::Matrix3x2F::Translation(morph.x, morph.y)
                    : baseXf;
                m_dc->SetTransform(baseXf);
                if (uiAlpha <= 0.01f)
                {
                }
                else if (morph.active && uiAlpha < 0.999f)
                {
                    ComPtr<ID2D1RoundedRectangleGeometry> clipGeo;
                    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
                        D2D1::RectF(px - kPad, py - kPad, px - kPad + pw, py - kPad + ph), pr, pr);
                    m_d2d->CreateRoundedRectangleGeometry(rr, &clipGeo);
                    m_dc->PushLayer(D2D1::LayerParameters(
                        D2D1::InfiniteRect(), clipGeo.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                        D2D1::IdentityMatrix(), uiAlpha), nullptr);
                    m_dc->SetTransform(contentXf);
                    DrawUi(ui, model, glass);
                    m_dc->SetTransform(baseXf);
                    m_dc->PopLayer();
                }
                else
                {
                    m_dc->SetTransform(contentXf);
                    DrawUi(ui, model, glass);
                }
                m_dc->EndDraw();
                m_dc->SetTarget(nullptr);
            }
        }
    }

    m_swap->Present(0, 0);
}

// ---------------------------------------------------------------------------
// Drawing helpers
// ---------------------------------------------------------------------------
void Renderer::FillRR(const R& r, float radius, D2D1_COLOR_F c)
{
    m_brush->SetColor(c);
    m_dc->FillRoundedRectangle(D2D1::RoundedRect(Rf(r), radius, radius), m_brush.Get());
}

void Renderer::StrokeRR(const R& r, float radius, D2D1_COLOR_F c, float width)
{
    m_brush->SetColor(c);
    const R i = r.Inset(width * 0.5f);
    m_dc->DrawRoundedRectangle(D2D1::RoundedRect(Rf(i), radius, radius), m_brush.Get(), width);
}

void Renderer::Text(const std::wstring& s, IDWriteTextFormat* f, const R& r, D2D1_COLOR_F c, DWRITE_TEXT_ALIGNMENT align)
{
    if (!f || s.empty())
    {
        return;
    }
    f->SetTextAlignment(align);
    // Contrast halo: keeps text crisp on clear glass without frosting the background
    if (m_halo.a > 0.0f)
    {
        m_brush->SetColor(m_halo);
        static const float off[8][2] = { {1,0},{-1,0},{0,1},{0,-1},{0.8f,0.8f},{-0.8f,0.8f},{0.8f,-0.8f},{-0.8f,-0.8f} };
        for (const auto& o : off)
        {
            const R hr{ r.x + o[0], r.y + o[1], r.w, r.h };
            m_dc->DrawText(s.c_str(), static_cast<UINT32>(s.size()), f, Rf(hr), m_brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }
    m_brush->SetColor(c);
    m_dc->DrawText(s.c_str(), static_cast<UINT32>(s.size()), f, Rf(r), m_brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

IDWriteTextFormat* Renderer::GlyphFormat(int size)
{
    auto it = m_glyphFmt.find(size);
    if (it != m_glyphFmt.end())
    {
        return it->second.Get();
    }
    ComPtr<IDWriteTextFormat> f;
    m_dw->CreateTextFormat(L"Segoe Fluent Icons", nullptr, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, static_cast<float>(size), L"en-us", &f);
    if (f)
    {
        f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    m_glyphFmt[size] = f;
    return f.Get();
}

void Renderer::Glyph(wchar_t g, float size, const R& r, D2D1_COLOR_F c)
{
    IDWriteTextFormat* f = GlyphFormat(static_cast<int>(size + 0.5f));
    if (!f)
    {
        return;
    }
    if (m_halo.a > 0.0f)
    {
        m_brush->SetColor(m_halo);
        static const float off[4][2] = { {0.8f,0},{-0.8f,0},{0,0.8f},{0,-0.8f} };
        for (const auto& o : off)
        {
            const R hr{ r.x + o[0], r.y + o[1], r.w, r.h };
            m_dc->DrawText(&g, 1, f, Rf(hr), m_brush.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
        }
    }
    m_brush->SetColor(c);
    m_dc->DrawText(&g, 1, f, Rf(r), m_brush.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
}

// Soft feathered scrim: calms the backdrop only under content, fades to fully clear at its edge
void Renderer::Scrim(const R& r, float radius, D2D1_COLOR_F c)
{
    constexpr int kSteps = 6;
    const float total = c.a;
    for (int k = 0; k < kSteps; ++k)
    {
        const float grow = (kSteps - 1 - k) * 3.0f;       // outermost layer first
        D2D1_COLOR_F lc = c;
        lc.a = total / kSteps * 1.1f;                      // layers overlap, centre ends near total
        FillRR(r.Inset(-grow), radius + grow, lc);
    }
}

void Renderer::GelIcon(const R& r, D2D1_COLOR_F color, wchar_t glyph)
{
    const float rad = r.w * 0.34f;

    // faux soft shadow
    FillRR({ r.x + 3, r.y + 9, r.w - 6, r.h - 6 }, rad, D2D1::ColorF(color.r * 0.5f, color.g * 0.5f, color.b * 0.6f, 0.10f));
    FillRR({ r.x + 1, r.y + 5, r.w - 2, r.h - 2 }, rad, D2D1::ColorF(color.r * 0.5f, color.g * 0.5f, color.b * 0.6f, 0.14f));

    // gel body
    ComPtr<ID2D1GradientStopCollection> stops;
    const D2D1_GRADIENT_STOP gs[2] = { { 0.0f, Lighten(color, 0.30f) }, { 1.0f, color } };
    if (SUCCEEDED(m_dc->CreateGradientStopCollection(gs, 2, &stops)))
    {
        ComPtr<ID2D1LinearGradientBrush> lg;
        if (SUCCEEDED(m_dc->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(r.x, r.y), D2D1::Point2F(r.x, r.y + r.h)),
                stops.Get(), &lg)))
        {
            m_dc->FillRoundedRectangle(D2D1::RoundedRect(Rf(r), rad, rad), lg.Get());
        }
    }

    // glossy highlight, top-left
    m_brush->SetColor(D2D1::ColorF(1, 1, 1, 0.34f));
    m_dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.x + r.w * 0.36f, r.y + r.h * 0.24f), r.w * 0.26f, r.h * 0.13f), m_brush.Get());
    StrokeRR(r, rad, D2D1::ColorF(1, 1, 1, 0.55f), 1.0f);

    Glyph(glyph, r.w * 0.44f, r, D2D1::ColorF(1, 1, 1, 0.98f));
}

void Renderer::Arc(float cx, float cy, float radius, float a0, float a1, D2D1_COLOR_F c, float width)
{
    if (a1 - a0 < 0.05f)
    {
        return;
    }
    m_brush->SetColor(c);
    if (a1 - a0 >= 359.9f)
    {
        m_dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius), m_brush.Get(), width);
        return;
    }
    auto pt = [&](float deg)
    {
        const float t = (deg - 90.0f) * 3.14159265f / 180.0f;
        return D2D1::Point2F(cx + radius * std::cos(t), cy + radius * std::sin(t));
    };
    ComPtr<ID2D1PathGeometry> geo;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(m_d2d->CreatePathGeometry(&geo)) || FAILED(geo->Open(&sink)))
    {
        return;
    }
    sink->BeginFigure(pt(a0), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddArc(D2D1::ArcSegment(pt(a1), D2D1::SizeF(radius, radius), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE,
        (a1 - a0 > 180.0f) ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();
    m_dc->DrawGeometry(geo.Get(), m_brush.Get(), width, m_roundCap.Get());
}

ID2D1Bitmap* Renderer::Icon(const Model& model, int appIndex)
{
    auto it = m_icons.find(appIndex);
    if (it != m_icons.end())
    {
        return it->second.Get();
    }

    // Load at most a few per frame so scrolling stays smooth
    static int loadedThisFrame = 0;
    static ULONGLONG lastFrame = 0;
    const ULONGLONG now = GetTickCount64();
    if (now != lastFrame)
    {
        lastFrame = now;
        loadedThisFrame = 0;
    }
    if (loadedThisFrame >= 4)
    {
        m_pendingIcons = true;
        return nullptr;
    }
    ++loadedThisFrame;

    ComPtr<ID2D1Bitmap> bmp;
    ComPtr<IShellItemImageFactory> factory;
    if (appIndex >= 0 && appIndex < static_cast<int>(model.apps.size()) &&
        SUCCEEDED(model.apps[appIndex].item.As(&factory)))
    {
        HBITMAP hbm = nullptr;
        if (SUCCEEDED(factory->GetImage(SIZE{ 64, 64 }, SIIGBF_ICONONLY, &hbm)) && hbm)
        {
            ComPtr<IWICBitmap> wb;
            ComPtr<IWICFormatConverter> conv;
            if (SUCCEEDED(m_wic->CreateBitmapFromHBITMAP(hbm, nullptr, WICBitmapUseAlpha, &wb)) &&
                SUCCEEDED(m_wic->CreateFormatConverter(&conv)) &&
                SUCCEEDED(conv->Initialize(wb.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                    nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            {
                m_dc->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp);
            }
            DeleteObject(hbm);
        }
    }
    m_icons[appIndex] = bmp;  // cache failures too (null)
    return bmp.Get();
}

ID2D1Bitmap* Renderer::PinnedIcon(const Model& model, const std::wstring& target)
{
    auto it = m_pinnedIcons.find(target);
    if (it != m_pinnedIcons.end())
    {
        return it->second.Get();
    }

    static constexpr wchar_t kPrefix[] = L"shell:AppsFolder\\";
    if (target.rfind(kPrefix, 0) == 0)
    {
        const std::wstring parsing = target.substr(wcslen(kPrefix));
        for (size_t i = 0; i < model.apps.size(); ++i)
        {
            if (_wcsicmp(model.apps[i].parsing.c_str(), parsing.c_str()) == 0)
            {
                if (ID2D1Bitmap* bmp = Icon(model, static_cast<int>(i)))
                {
                    m_pinnedIcons[target] = bmp;
                    return bmp;
                }
                break;
            }
        }
    }

    std::wstring resolved = target;
    if (target.find(L'\\') == std::wstring::npos && target.find(L':') == std::wstring::npos)
    {
        wchar_t full[MAX_PATH]{};
        if (SearchPathW(nullptr, target.c_str(), nullptr, MAX_PATH, full, nullptr) > 0)
        {
            resolved = full;
        }
    }

    ComPtr<ID2D1Bitmap> bmp;
    ComPtr<IShellItem> item;
    ComPtr<IShellItemImageFactory> factory;
    if (SUCCEEDED(SHCreateItemFromParsingName(resolved.c_str(), nullptr, IID_PPV_ARGS(&item))) &&
        SUCCEEDED(item.As(&factory)))
    {
        HBITMAP hbm = nullptr;
        if (SUCCEEDED(factory->GetImage(SIZE{ 64, 64 }, SIIGBF_ICONONLY, &hbm)) && hbm)
        {
            ComPtr<IWICBitmap> wb;
            ComPtr<IWICFormatConverter> conv;
            if (SUCCEEDED(m_wic->CreateBitmapFromHBITMAP(hbm, nullptr, WICBitmapUseAlpha, &wb)) &&
                SUCCEEDED(m_wic->CreateFormatConverter(&conv)) &&
                SUCCEEDED(conv->Initialize(wb.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                    nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            {
                m_dc->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp);
            }
            DeleteObject(hbm);
        }
    }

    m_pinnedIcons[target] = bmp;
    return bmp.Get();
}

// ---------------------------------------------------------------------------
// The UI
// ---------------------------------------------------------------------------
void Renderer::DrawUi(const Ui& ui, const Model& model, const GlassParams& glass)
{
    PalS P = MakePal(glass.dark);
    P.salmon = glass.accent;
    m_pendingIcons = false;
    const float bright = std::clamp((m_snapLuma - 0.42f) / 0.45f, 0.0f, 1.0f);
    m_halo = (bright > 0.0f)
        ? D2D1::ColorF(0.06f, 0.08f, 0.14f, 0.26f * bright)
        : D2D1::ColorF(0, 0, 0, 0);

    if (m_qpcFreq.QuadPart == 0)
    {
        QueryPerformanceFrequency(&m_qpcFreq);
    }
    LARGE_INTEGER nowQpc{};
    QueryPerformanceCounter(&nowQpc);
    float dt = 0.016f;
    if (m_lastUiQpc.QuadPart != 0 && m_qpcFreq.QuadPart > 0)
    {
        dt = std::clamp(static_cast<float>(nowQpc.QuadPart - m_lastUiQpc.QuadPart) / static_cast<float>(m_qpcFreq.QuadPart), 0.001f, 0.05f);
    }
    m_lastUiQpc = nowQpc;
    const float ease = 1.0f - std::exp(-18.0f * dt);
    m_uiAnimating = false;

    const float navTarget = (ui.page == Page::AllApps) ? 1.0f : 0.0f;
    if (std::fabs(navTarget - m_navSlide) > 0.004f)
    {
        m_navSlide += (navTarget - m_navSlide) * ease;
        m_uiAnimating = true;
    }
    else
    {
        m_navSlide = navTarget;
    }

    auto keyOf = [](K k, int i) -> uint64_t { return (static_cast<uint64_t>(k) << 32) | static_cast<uint32_t>(i); };
    const uint64_t curHoverKey = (ui.hover.k != K::None) ? keyOf(ui.hover.k, ui.hover.i) : 0;
    if (curHoverKey != 0 && m_hoverAnim.find(curHoverKey) == m_hoverAnim.end())
    {
        m_hoverAnim[curHoverKey] = 0.0f;
    }
    for (auto it = m_hoverAnim.begin(); it != m_hoverAnim.end(); )
    {
        const float target = (it->first == curHoverKey) ? 1.0f : 0.0f;
        if (std::fabs(target - it->second) > 0.005f)
        {
            it->second += (target - it->second) * ease;
            m_uiAnimating = true;
            ++it;
        }
        else if (target == 0.0f)
        {
            it = m_hoverAnim.erase(it);
        }
        else
        {
            it->second = 1.0f;
            ++it;
        }
    }

    auto hov = [&](K k, int i) { return ui.hover.k == k && ui.hover.i == i; };
    auto animHov = [&](K k, int i) -> float
    {
        if (k == K::None) return 0.0f;
        auto it = m_hoverAnim.find(keyOf(k, i));
        return (it != m_hoverAnim.end()) ? it->second : 0.0f;
    };

    // ---- 1. Top Floating Header Bar ----
    {
        const R lg = L::Logo();
        if (m_logoBmp)
        {
            const D2D1_RECT_F dst = Rf(lg);
            m_dc->DrawBitmap(m_logoBmp.Get(), &dst);
        }

        std::wstring title;
        if (ui.page == Page::Search)
        {
            title = ui.query.empty() ? L"Search apps" : ui.query;
        }
        else
        {
            SYSTEMTIME st{};
            GetLocalTime(&st);
            const wchar_t* g = st.wHour < 12 ? L"Good morning" : (st.wHour < 18 ? L"Good afternoon" : L"Good evening");
            title = std::wstring(g) + L", " + model.user;
        }
        Text(title, m_fTitle.Get(), L::Title(), (ui.page == Page::Search && ui.query.empty()) ? P.muted : P.text);

        // Segmented glass tab switcher (Pinned | All apps) with smooth sliding pill
        const R segTrack{ 404, 21, 212, 38 };
        FillRR(segTrack, 19.0f, P.card);
        StrokeRR(segTrack, 19.0f, P.edge);
        if (ui.page != Page::Search)
        {
            const R ind{ 408.0f + 104.0f * m_navSlide, 25.0f, 100.0f, 30.0f };
            FillRR(ind, 15.0f, P.salmon);
            StrokeRR(ind, 15.0f, D2D1::ColorF(1, 1, 1, 0.55f));
        }
        static const wchar_t* names[2] = { L"Pinned", L"All apps" };
        static const wchar_t glyphs[2] = { 0xE718, 0xE71D };
        for (int i = 0; i < 2; ++i)
        {
            const R r = L::NavRect(i);
            const float ha = animHov(K::Nav, i);
            const bool sel = (i == 0 && ui.page == Page::Pinned) || (i == 1 && ui.page == Page::AllApps);
            if (!sel && ha > 0.01f)
            {
                FillRR(r, 15.0f, D2D1::ColorF(1, 1, 1, 0.14f * ha));
            }
            const D2D1_COLOR_F fg = sel ? P.white : P.text;
            Glyph(glyphs[i], 13.0f, { r.x + 10, r.y, 18, r.h }, fg);
            Text(names[i], sel ? m_fSemi.Get() : m_fSmall.Get(), { r.x + 30, r.y, r.w - 36, r.h }, fg);
        }

        // Customize pencil + User avatar
        const R eb = L::EditBtn();
        const float ebh = animHov(K::EditBtn, 0);
        FillRR(eb, 17.0f, ui.customizeMode ? P.salmon : D2D1::ColorF(1, 1, 1, 0.14f + 0.12f * ebh));
        StrokeRR(eb, 17.0f, P.edge);
        Glyph(ui.customizeMode ? 0xE73E : 0xE70F, 14.0f, eb, P.white);

        const R av = L::Avatar();
        const float avh = animHov(K::Avatar, 0);
        FillRR(av, 20.0f, avh > 0.01f ? Lighten(P.salmon, 0.18f * avh) : P.salmon);
        StrokeRR(av, 20.0f, D2D1::ColorF(1, 1, 1, 0.85f), 2.0f);
        const std::wstring initial = model.user.empty() ? L"?" : model.user.substr(0, 1);
        Text(initial, m_fSemi.Get(), av, P.white, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // ---- 2. Left Floating Utility Rail + Bottom-Left Action Dock ----
    {
        const R rail = L::Sidebar();
        FillRR(rail, 26.0f, D2D1::ColorF(1, 1, 1, 0.06f));
        StrokeRR(rail, 26.0f, P.edge);

        const int nSide = std::min<int>(5, static_cast<int>(model.sideTools.size()));
        for (int i = 0; i < nSide; ++i)
        {
            const Pinned& st = model.sideTools[i];
            const R r = L::SideTool(i);
            const float ha = animHov(K::SideTool, i);
            FillRR(r, 16.0f, D2D1::ColorF(1, 1, 1, 0.05f + 0.18f * ha));
            if (ha > 0.02f)
            {
                StrokeRR(r, 16.0f, D2D1::ColorF(1, 1, 1, 0.38f * ha));
            }
            if (ID2D1Bitmap* sbmp = PinnedIcon(model, st.target))
            {
                const R ib{ r.x + 10, r.y + 8, 24, 24 };
                FillRR(ib.Inset(-2), 8.0f, D2D1::ColorF(1, 1, 1, 0.16f + 0.10f * ha));
                const D2D1_RECT_F dst = Rf(ib.Inset(2));
                m_dc->DrawBitmap(sbmp, &dst);
            }
            else
            {
                Glyph(st.glyph, 15.0f, { r.x + 8, r.y, 28, r.h }, ha > 0.5f ? P.salmon : P.text);
            }
            Text(st.name, m_fBody.Get(), { r.x + 42, r.y, r.w - (ui.customizeMode ? 72.0f : 48.0f), r.h }, P.text);
            if (ui.customizeMode)
            {
                const R rm = L::SideRemove(i);
                FillRR(rm, 11.0f, hov(K::SideRemove, i) ? P.salmon : P.cardHover);
                Glyph(0xE711, 10.0f, rm, P.white);
            }
        }
        if (ui.customizeMode && nSide < 5)
        {
            const R r = L::SideTool(nSide);
            const bool h = hov(K::AddSideSlot, 0);
            FillRR(r, 16.0f, h ? P.cardHover : P.card);
            StrokeRR(r, 16.0f, P.salmon, 1.0f);
            Glyph(0xE710, 14.0f, { r.x + 10, r.y, 28, r.h }, P.salmon);
            Text(L"Add tool...", m_fBody.Get(), { r.x + 42, r.y, r.w - 48, r.h }, P.text);
        }

        // Bottom-left action dock capsule (Lock / Settings / Power)
        const R dock{ 18, 504, 166, 50 };
        FillRR(dock, 25.0f, P.card);
        StrokeRR(dock, 25.0f, P.edge);
        const wchar_t rg[3] = { 0xE72E, 0xE713, 0xE7E8 };
        const D2D1_COLOR_F rc[3] = { P.salmon, P.lav, P.white };
        for (int i = 0; i < 3; ++i)
        {
            const R r = L::RoundBtn(i);
            const float ha = (i == 2 && ui.powerOpen) ? 1.0f : animHov(K::RoundBtn, i);
            D2D1_COLOR_F fill = rc[i];
            fill.a = (i == 2) ? (0.18f + 0.28f * ha) : (0.72f + 0.28f * ha);
            FillRR(r, 18.0f, fill);
            StrokeRR(r, 18.0f, D2D1::ColorF(1, 1, 1, 0.35f + 0.35f * ha));
            Glyph(rg[i], 15.0f, r, P.white);
        }
    }

    // ---- 3. Center Bento Stage (Pinned Grid / All Apps / Live Search) ----
    {
        const R stage{ 198, 76, 418, 414 };
        FillRR(stage, 28.0f, D2D1::ColorF(1, 1, 1, 0.06f));
        StrokeRR(stage, 28.0f, P.edge);

        if (ui.page == Page::Search)
        {
            const R sb{ 212, 86, 390, 32 };
            FillRR(sb, 16.0f, P.cardHover);
            StrokeRR(sb, 16.0f, P.salmon, 1.2f);
            Glyph(0xE721, 13.0f, { sb.x + 10, sb.y, 24, sb.h }, P.text);
            const std::wstring disp = ui.query.empty() ? L"Type to search apps..." : (ui.query + L"|");
            Text(disp, m_fBody.Get(), { sb.x + 36, sb.y, sb.w - 46, sb.h }, ui.query.empty() ? P.muted : P.text);
        }
        else
        {
            std::wstring crumb = ui.customizeMode ? L"Customize: " : L"";
            switch (ui.page)
            {
            case Page::Pinned:  crumb += ui.customizeMode ? L"Edit Pinned & Sidebar" : L"PINNED APPS"; break;
            case Page::AllApps: crumb += ui.customizeMode ? L"Click +Pin or +Side" : L"ALL APPS"; break;
            default: break;
            }
            Text(crumb, m_fSmall.Get(), L::Breadcrumb(), ui.customizeMode ? P.salmon : P.muted);
            if (ui.customizeMode)
            {
                const R bb = L::BrowseBtn();
                const bool bh = hov(K::BrowseBtn, 0);
                FillRR(bb, 14.0f, bh ? P.salmon : P.card);
                StrokeRR(bb, 14.0f, P.edge);
                Text(L"+ Browse", m_fSmall.Get(), bb, P.white, DWRITE_TEXT_ALIGNMENT_CENTER);
            }
        }
    }

    // ---- content: tiles or list ----
    if (ui.page == Page::Pinned)
    {
        const int n = std::min<int>(6, static_cast<int>(model.pinned.size()));
        for (int i = 0; i < n; ++i)
        {
            const Pinned& pin = model.pinned[i];
            R r = L::Tile(i);
            const float ha = animHov(K::Tile, i);
            r.y -= 5.0f * ha;

            // Spacious Bento Liquid Glass tile with smooth animated hover lift & specular sheen
            FillRR(r, 26.0f, D2D1::ColorF(1, 1, 1, 0.07f + 0.16f * ha));
            StrokeRR(r, 26.0f, D2D1::ColorF(1, 1, 1, 0.22f + 0.42f * ha), 1.0f + 0.3f * ha);
            if (ha > 0.02f)
            {
                FillRR({ r.x + 20, r.y + 1, r.w - 40, 2.0f }, 1.0f, D2D1::ColorF(1, 1, 1, 0.50f * ha));
            }

            const R iconBox{ r.x + (r.w - 52) * 0.5f, r.y + 28, 52, 52 };
            if (ID2D1Bitmap* pbmp = PinnedIcon(model, pin.target))
            {
                const D2D1_RECT_F dst = Rf(iconBox);
                m_dc->DrawBitmap(pbmp, &dst);
            }
            else
            {
                const D2D1_COLOR_F tc = TintColor(P, pin.tint);
                GelIcon(iconBox, pin.tint == 2 ? P.amber : tc, pin.glyph);
            }
            Text(pin.name, m_fSemi.Get(), { r.x + 8, r.y + r.h - 44, r.w - 16, 26 }, P.text, DWRITE_TEXT_ALIGNMENT_CENTER);
            if (ui.customizeMode)
            {
                const R rm = L::TileRemove(i);
                FillRR(rm, 11.0f, hov(K::TileRemove, i) ? P.salmon : P.cardHover);
                Glyph(0xE711, 10.0f, rm, P.white);
                if (i > 0)
                {
                    const R mv = L::TileMove(i);
                    FillRR(mv, 11.0f, hov(K::TileMove, i) ? P.salmon : P.cardHover);
                    Glyph(0xE72B, 10.0f, mv, P.white);
                }
            }
        }
        if (ui.customizeMode && n < 6)
        {
            const R r = L::Tile(n);
            const bool h = hov(K::AddPinnedSlot, 0);
            FillRR(r, 26.0f, h ? P.cardHover : P.card);
            StrokeRR(r, 26.0f, P.salmon, 1.2f);
            Glyph(0xE710, 24.0f, { r.x, r.y + 42, r.w, 36 }, P.salmon);
            Text(L"Add App", m_fSemi.Get(), { r.x + 8, r.y + 88, r.w - 16, 24 }, P.text, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }
    else
    {
        const R area = L::ListArea();
        if (model.rows.empty())
        {
            Text(ui.page == Page::Search ? L"No matching apps" : L"Nothing here yet", m_fBody.Get(),
                { area.x, area.y + 20, area.w, 30 }, P.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        for (int i = 0; i < L::kListRows; ++i)
        {
            const int idx = ui.scroll + i;
            if (idx >= static_cast<int>(model.rows.size()))
            {
                break;
            }
            const Row& row = model.rows[idx];
            const R rr = L::ListRow(i);
            const bool h = hov(K::Row, i);
            const bool sel = (idx == ui.selected && ui.hover.k != K::Row);
            if (h || sel)
            {
                FillRR(rr.Inset(2), 16.0f, P.cardHover);
                StrokeRR(rr.Inset(2), 16.0f, sel ? P.salmon : P.edge);
            }
            const R ic{ rr.x + 14, rr.y + 8, 28, 28 };
            if (row.appIndex >= 0)
            {
                if (ID2D1Bitmap* bmp = Icon(model, row.appIndex))
                {
                    const D2D1_RECT_F dst = Rf(ic);
                    m_dc->DrawBitmap(bmp, &dst);
                }
                else
                {
                    FillRR(ic, 9.0f, P.card);
                }
            }
            else
            {
                GelIcon(ic, P.lav, 0xE8A5);
            }
            Text(row.title, m_fBody.Get(), { rr.x + 56, rr.y, rr.w - (ui.customizeMode ? 158.0f : 76.0f), rr.h }, P.text);
            if (ui.customizeMode)
            {
                const ULONGLONG now = GetTickCount64();
                const bool pinTick  = (ui.toastKind == K::RowPin  && ui.toastRow == idx && now < ui.toastUntil);
                const bool sideTick = (ui.toastKind == K::RowSide && ui.toastRow == idx && now < ui.toastUntil);

                const R rp = L::RowPin(i);
                const R rs = L::RowSide(i);
                FillRR(rp, 10.0f, pinTick ? P.mint : (hov(K::RowPin, i) ? P.salmon : P.card));
                StrokeRR(rp, 10.0f, P.edge);
                if (pinTick)
                    Glyph(0xE73E, 12.0f, rp, P.white);
                else
                    Text(L"+Pin", m_fSmall.Get(), rp, hov(K::RowPin, i) ? P.white : P.text, DWRITE_TEXT_ALIGNMENT_CENTER);

                FillRR(rs, 10.0f, sideTick ? P.mint : (hov(K::RowSide, i) ? P.salmon : P.card));
                StrokeRR(rs, 10.0f, P.edge);
                if (sideTick)
                    Glyph(0xE73E, 12.0f, rs, P.white);
                else
                    Text(L"+Side", m_fSmall.Get(), rs, hov(K::RowSide, i) ? P.white : P.text, DWRITE_TEXT_ALIGNMENT_CENTER);
            }
        }
        if (static_cast<int>(model.rows.size()) > L::kListRows)
        {
            const float frac = static_cast<float>(L::kListRows) / static_cast<float>(model.rows.size());
            const float trackH = area.h - 8;
            const float thumbH = std::max(24.0f, trackH * frac);
            const float maxScroll = static_cast<float>(model.rows.size() - L::kListRows);
            const float ty = area.y + 4 + (trackH - thumbH) * (maxScroll > 0 ? ui.scroll / maxScroll : 0.0f);
            FillRR({ area.x + area.w - 5, ty, 3, thumbH }, 1.5f, P.track);
        }
    }

    // ---- bottom bar: quick launch trio + primary CTA ----
    {
        const R trio = L::Trio();
        FillRR(trio, 24.0f, P.card);
        StrokeRR(trio, 24.0f, P.edge);
        const int nBar = std::min<int>(3, static_cast<int>(model.bottomBar.size()));
        for (int i = 0; i < nBar; ++i)
        {
            const R b = L::BarBtn(i);
            if (hov(K::BarBtn, i))
            {
                FillRR(b, 20.0f, P.cardHover);
            }
            Glyph(model.bottomBar[i].glyph, 18.0f, b, P.text);
        }
        FillRR({ trio.x + trio.w / 2 - 22, trio.y + trio.h - 7, 44, 3 }, 1.5f, D2D1::ColorF(P.muted.r, P.muted.g, P.muted.b, 0.5f));

        const R cta = L::Cta();
        D2D1_COLOR_F f = P.salmon;
        FillRR(cta, 24.0f, hov(K::Cta, 0) ? Lighten(f, 0.12f) : f);
        StrokeRR(cta, 24.0f, D2D1::ColorF(1, 1, 1, 0.5f));
        Glyph(0xE721, 14.0f, { cta.x + 14, cta.y, 24, cta.h }, P.white);
        Text(L"Search", m_fSemi.Get(), { cta.x + 40, cta.y, cta.w - 48, cta.h }, P.white);
    }

    // ---- ring widget: modern animated battery / memory gauge ----
    {
        const R c = L::RingCard();
        const float ha = animHov(K::BatteryCard, 0);
        FillRR(c, 26.0f, D2D1::ColorF(1, 1, 1, 0.14f + 0.10f * ha));
        StrokeRR(c, 26.0f, D2D1::ColorF(1, 1, 1, 0.36f + 0.28f * ha));

        int pct = 0;
        bool charging = false;
        const wchar_t* label = L"Memory in use";
        SYSTEM_POWER_STATUS sps{};
        if (GetSystemPowerStatus(&sps) && sps.BatteryLifePercent <= 100 && !(sps.BatteryFlag & 128))
        {
            pct = sps.BatteryLifePercent;
            charging = (sps.ACLineStatus == 1);
            label = charging ? L"Charging" : L"Battery";
        }
        else
        {
            MEMORYSTATUSEX ms{ sizeof(ms) };
            if (GlobalMemoryStatusEx(&ms))
            {
                pct = static_cast<int>(ms.dwMemoryLoad);
            }
        }

        const float targetPct = static_cast<float>(std::clamp(pct, 0, 100));
        const float wEase = 1.0f - std::exp(-9.5f * dt);
        if (std::fabs(targetPct - m_ringPct) > 0.15f)
        {
            m_ringPct += (targetPct - m_ringPct) * wEase;
            m_uiAnimating = true;
        }
        else
        {
            m_ringPct = targetPct;
        }

        const D2D1_COLOR_F ringCol = charging ? Rgb(72, 232, 180)
                                   : (pct <= 20 ? P.salmon : (pct <= 45 ? P.amber : P.mint));

        const float cx = c.x + c.w * 0.5f, cy = c.y + 68.0f, rad = 46.0f, wdt = 9.0f;
        Arc(cx, cy, rad, 0.0f, 360.0f, D2D1::ColorF(1, 1, 1, 0.14f), wdt);

        const float sweep = std::clamp(m_ringPct, 0.0f, 100.0f) * 3.6f;
        if (sweep > 0.5f)
        {
            Arc(cx, cy, rad, 0.0f, sweep, D2D1::ColorF(ringCol.r, ringCol.g, ringCol.b, 0.24f), wdt + 6.0f);
            Arc(cx, cy, rad, 0.0f, sweep, ringCol, wdt);
        }

        const int dispPct = static_cast<int>(std::lround(m_ringPct));
        Glyph(charging ? 0xE945 : 0xE83F, 13.0f, { cx - 14, cy - 30, 28, 16 }, ringCol);
        Text(std::to_wstring(dispPct) + L"%", m_fTitle.Get(), { cx - 42, cy - 12, 84, 34 }, P.text, DWRITE_TEXT_ALIGNMENT_CENTER);
        Text(label, m_fSmall.Get(), { c.x + 8, c.y + c.h - 32, c.w - 16, 22 }, P.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // ---- live memory card with smooth animated Liquid Glass progress bar ----
    {
        const R c = L::SysCard();
        const float ha = animHov(K::SysCard, 0);
        FillRR(c, 26.0f, D2D1::ColorF(1, 1, 1, 0.14f + 0.10f * ha));
        StrokeRR(c, 26.0f, D2D1::ColorF(1, 1, 1, 0.36f + 0.28f * ha));

        MEMORYSTATUSEX ms{ sizeof(ms) };
        GlobalMemoryStatusEx(&ms);
        const double totalGb = static_cast<double>(ms.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0);
        const double usedGb  = static_cast<double>(ms.ullTotalPhys - ms.ullAvailPhys) / (1024.0 * 1024.0 * 1024.0);
        const int pct = static_cast<int>(ms.dwMemoryLoad);

        const float targetMem = static_cast<float>(std::clamp(pct, 0, 100));
        const float wEase = 1.0f - std::exp(-9.5f * dt);
        if (std::fabs(targetMem - m_memPct) > 0.15f)
        {
            m_memPct += (targetMem - m_memPct) * wEase;
            m_uiAnimating = true;
        }
        else
        {
            m_memPct = targetMem;
        }

        const D2D1_COLOR_F barCol = pct > 80 ? P.salmon : (pct > 60 ? P.amber : P.mint);
        FillRR({ c.x + 16, c.y + 18, 8, 8 }, 4.0f, barCol);
        Text(L"Memory", m_fSemi.Get(), { c.x + 30, c.y + 10, 90, 24 }, P.text);
        Text(std::to_wstring(static_cast<int>(std::lround(m_memPct))) + L"%", m_fSemi.Get(),
            { c.x + 120, c.y + 10, c.w - 136, 24 }, P.text, DWRITE_TEXT_ALIGNMENT_TRAILING);

        wchar_t memBuf[48]{};
        swprintf_s(memBuf, L"%.1f / %.1f GB used", usedGb, totalGb);
        Text(memBuf, m_fSmall.Get(), { c.x + 16, c.y + 38, c.w - 32, 20 }, P.muted);

        const R bar{ c.x + 16, c.y + 70, c.w - 32, 10 };
        FillRR(bar, 5.0f, D2D1::ColorF(1, 1, 1, 0.14f));
        StrokeRR(bar, 5.0f, D2D1::ColorF(1, 1, 1, 0.24f), 1.0f);
        const float fillW = std::max(10.0f, bar.w * std::clamp(m_memPct / 100.0f, 0.0f, 1.0f));
        FillRR({ bar.x - 1, bar.y - 1, fillW + 2, bar.h + 2 }, 6.0f, D2D1::ColorF(barCol.r, barCol.g, barCol.b, 0.24f));
        FillRR({ bar.x, bar.y, fillW, bar.h }, 5.0f, barCol);
        if (fillW > 14.0f)
        {
            FillRR({ bar.x + 4, bar.y + 1.5f, fillW - 8, 2.0f }, 1.0f, D2D1::ColorF(1, 1, 1, 0.45f));
        }
    }

    // ---- quick access 2x2 card ----
    {
        const R c = L::QuickCard();
        FillRR(c, 24.0f, P.card);
        StrokeRR(c, 24.0f, P.edge);
        FillRR({ c.x + 16, c.y + 18, 8, 8 }, 4.0f, P.lav);
        Text(L"Quick Access", m_fSemi.Get(), { c.x + 30, c.y + 10, c.w - 46, 24 }, P.text);

        const D2D1_COLOR_F qCols[4] = { P.salmon, P.lav, P.mint, P.amber };
        const int nQuick = std::min<int>(4, static_cast<int>(model.quickAccess.size()));
        for (int i = 0; i < nQuick; ++i)
        {
            const Pinned& qa = model.quickAccess[i];
            const R qt = L::QuickTile(i);
            const bool h = hov(K::QuickTile, i);
            FillRR(qt, 14.0f, h ? P.cardHover : D2D1::ColorF(1, 1, 1, glass.dark ? 0.05f : 0.12f));
            if (h) StrokeRR(qt, 14.0f, P.edge);
            Glyph(qa.glyph, 16.0f, { qt.x, qt.y + 6, qt.w, 24 }, qCols[qa.tint % 4]);
            Text(qa.name, m_fSmall.Get(), { qt.x + 4, qt.y + 30, qt.w - 8, 18 }, P.text, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }

    // ---- power popup (opened from bottom-left Power button) ----
    if (ui.powerOpen)
    {
        const R pp = L::PowerPopup();
        FillRR(pp, 22.0f, P.popup);
        StrokeRR(pp, 22.0f, P.edge);
        static const wchar_t* pn[4] = { L"Lock", L"Sleep", L"Restart", L"Shut down" };
        static const wchar_t pg[4] = { 0xE72E, 0xE708, 0xE777, 0xE7E8 };
        for (int i = 0; i < 4; ++i)
        {
            const R r = L::PowerItem(i);
            if (hov(K::PowerItem, i))
            {
                FillRR(r, 14.0f, i == 3 ? D2D1::ColorF(P.salmon.r, P.salmon.g, P.salmon.b, 0.9f) : P.cardHover);
            }
            const bool hotDanger = hov(K::PowerItem, i) && i == 3;
            Glyph(pg[i], 15.0f, { r.x + 6, r.y, 30, r.h }, hotDanger ? P.white : P.text);
            Text(pn[i], m_fBody.Get(), { r.x + 44, r.y, r.w - 52, r.h }, hotDanger ? P.white : P.text);
        }
    }
}

} // namespace lstart