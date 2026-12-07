#include "GlassPanel.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <d2d1_1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wincodec.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace lstart
{

namespace
{

constexpr float kPW = 460.0f;
constexpr float kPH = 438.0f;
constexpr float kPad = 24.0f;
constexpr float kWinW = kPW + 2.0f * kPad;
constexpr float kWinH = kPH + 2.0f * kPad;
constexpr float kRad = 30.0f;

constexpr char kPanelShader[] = R"(
Texture2D    Snap : register(t0);
SamplerState Smp  : register(s0);

cbuffer P : register(b0)
{
    float4 Panel;
    float2 SnapSize;
    float2 WinSize;
    float4 Misc;   // radius, bevel, refract, frost
    float2 SnapOrigin;
    float2 Pad2;   // scale, 0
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

float3 Fetch(float2 px, float lod)
{
    return Snap.SampleLevel(Smp, clamp(px / SnapSize, 0.001, 0.999), lod).rgb;
}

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
    float2 pw = input.UV * WinSize;
    float2 hs = Panel.zw * 0.5;
    float2 p  = pw - (Panel.xy + hs);
    float  r  = min(Misc.x, min(hs.x, hs.y));

    float dist = sdRoundedBox(p, hs, r);
    float cov  = saturate(0.5 - dist);
    float sd   = sdRoundedBox(p - float2(0.0, Panel.x * 0.28), hs, r);
    float sh   = exp(-pow(max(sd, 0.0) / (Panel.x * 0.55), 2.0)) * 0.24;
    if (cov <= 0.0) return float4(0.0, 0.0, 0.0, sh);

    float bevel = max(min(Misc.y, min(hs.x, hs.y) * 0.7), 1.0);
    float x     = clamp(-dist / bevel, 0.02, 1.0);
    float edgeT = 1.0 - saturate(-dist / bevel);
    float2 n    = calcNormal(p, hs, r);

    float bend = pow(1.0 - x, 2.3) * min(Misc.z, bevel * 0.95);
    float2 magnify = -clamp(p, -hs.y, hs.y) * 0.036;
    float2 off  = -n * bend + magnify;
    float2 base = SnapOrigin + pw;

    float body = smoothstep(0.0, 0.68, x);
    float blurLod = lerp(0.55, 2.75, body);
    float blurRad = lerp(0.04, 0.25, body) * Misc.z;
    float disp = lerp(0.006, 0.034, pow(edgeT, 1.5));
    float3 col;
    col.r = Frost(base + off * (1.0 - disp), blurRad, blurLod).r;
    col.g = Frost(base + off,                blurRad, blurLod).g;
    col.b = Frost(base + off * (1.0 + disp), blurRad, blurLod).b;

    float colLuma = dot(col, float3(0.2126, 0.7152, 0.0722));
    col = lerp(colLuma.xxx, col, 1.22);
    col = lerp(col, float3(248.0, 251.0, 255.0) / 255.0, Misc.w);

    float lit   = pow(abs(dot(n, float2(-0.707, -0.707))), 2.6);
    float scale = Pad2.x;
    float depth = -dist;
    float u = (depth - 1.2 * scale) / (1.05 * scale);
    float edgeLine = exp(-u * u);
    float glow = pow(edgeT, 3.2);
    col += edgeLine * (0.14 + 0.72 * lit);
    col += glow * (0.025 + 0.20 * lit);

    float pool = exp(-pow((depth - 7.5 * scale) / (4.5 * scale), 2.0));
    col += pool * (0.09 * lit + 0.025);
    float vy = saturate((pw.y - Panel.y) / Panel.w);
    float vx = saturate((pw.x - Panel.x) / Panel.z);
    col += pow(saturate(1.0 - (vy * 0.85 + vx * 0.25)), 2.2) * 0.045;

    float a = cov + sh * (1.0 - cov);
    return float4(saturate(col) * cov, a);
}
)";

struct alignas(16) PanelCB
{
    float panel[4];
    float snapSize[2];
    float winSize[2];
    float misc[4];
    float snapOrigin[2];
    float pad2[2];
};

struct R { float x, y, w, h; bool Hit(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; } };
D2D1_RECT_F Rf(const R& r) { return D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h); }

// Hit IDs: 0..3 toggles, 4 Open Taskbar Settings, 5 Open Start Menu, 6 Hide to Tray, 7 Close (X)
R ItemRect(int id)
{
    switch (id)
    {
    case 0: return { 20, 74,  420, 40 };
    case 1: return { 20, 118, 420, 40 };
    case 2: return { 20, 162, 420, 40 };
    case 3: return { 20, 206, 420, 40 };
    case 4: return { 34, 332, 196, 32 };
    case 5: return { 20, 384, 152, 36 };
    case 6: return { 308, 384, 132, 36 };
    case 7: return { 412, 20, 28, 28 };
    default: return {};
    }
}

} // namespace

struct GlassPanel::Impl
{
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<IDXGISwapChain1> swap;
    ComPtr<IDCompositionDevice> dcomp;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> visual;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Texture2D> snapTex;
    ComPtr<ID3D11ShaderResourceView> snapSrv;
    UINT snapW = 0, snapH = 0;
    float snapLuma = 0.0f;

    ComPtr<ID2D1Factory1> d2d;
    ComPtr<ID2D1Device> d2dDev;
    ComPtr<ID2D1DeviceContext> dc;
    ComPtr<ID2D1SolidColorBrush> brush;
    ComPtr<IDWriteFactory> dw;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<ID2D1Bitmap> logoBmp;
    ComPtr<IDWriteTextFormat> fTitle, fSemi, fBody, fSmall, fGlyph;
};

void GlassPanel::Show(HINSTANCE hInst, const PanelCallbacks& cb)
{
    m_cb = cb;
    if (!m_hwnd)
    {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = WndProc;
        wc.hInstance = hInst;
        wc.lpszClassName = L"GlassOSLiquidPanelWindow";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);

        m_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW, wc.lpszClassName,
            L"GlassOS Control Panel", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, hInst, this);
        if (!m_hwnd) return;
        SetWindowDisplayAffinity(m_hwnd, 0x00000011 /* WDA_EXCLUDEFROMCAPTURE */);
        if (!InitGraphics()) return;
    }

    HMONITOR mon = MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    const float dpiScale = static_cast<float>(GetDpiForWindow(m_hwnd)) / 96.0f;
    m_scale = dpiScale;
    const UINT w = static_cast<UINT>(std::lround(kWinW * m_scale));
    const UINT h = static_cast<UINT>(std::lround(kWinH * m_scale));
    const int x = mi.rcMonitor.left + ((mi.rcMonitor.right - mi.rcMonitor.left) - static_cast<int>(w)) / 2;
    const int y = mi.rcMonitor.top + ((mi.rcMonitor.bottom - mi.rcMonitor.top) - static_cast<int>(h)) / 2;

    SetWindowPos(m_hwnd, HWND_TOP, x, y, static_cast<int>(w), static_cast<int>(h), SWP_NOACTIVATE);
    Resize(w, h, m_scale);
    CaptureBackdrop();
    Render();
    ShowWindow(m_hwnd, SW_SHOW);
    SetForegroundWindow(m_hwnd);
}

void GlassPanel::Refresh()
{
    if (m_hwnd && IsWindowVisible(m_hwnd))
    {
        CaptureBackdrop();
        Render();
    }
}

void GlassPanel::Destroy()
{
    if (m_hwnd)
    {
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
    delete m_impl;
    m_impl = nullptr;
}

bool GlassPanel::InitGraphics()
{
    m_impl = new Impl();
    auto* d = m_impl;
    D3D_FEATURE_LEVEL fl{};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &d->dev, &fl, &d->ctx)))
        return false;
    if (FAILED(d->dev.As(&d->dxgiDev))) return false;
    ComPtr<IDXGIAdapter> ad;
    if (FAILED(d->dxgiDev->GetAdapter(&ad)) || FAILED(ad->GetParent(IID_PPV_ARGS(&d->factory)))) return false;
    if (FAILED(DCompositionCreateDevice(d->dxgiDev.Get(), IID_PPV_ARGS(&d->dcomp))) ||
        FAILED(d->dcomp->CreateTargetForHwnd(m_hwnd, TRUE, &d->target)) ||
        FAILED(d->dcomp->CreateVisual(&d->visual)) ||
        FAILED(d->target->SetRoot(d->visual.Get())))
        return false;

    ComPtr<ID3DBlob> vsb, psb;
    if (FAILED(D3DCompile(kPanelShader, sizeof(kPanelShader) - 1, nullptr, nullptr, nullptr, "VSMain", "vs_5_0", 0, 0, &vsb, nullptr)) ||
        FAILED(D3DCompile(kPanelShader, sizeof(kPanelShader) - 1, nullptr, nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &psb, nullptr)))
        return false;
    if (FAILED(d->dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &d->vs)) ||
        FAILED(d->dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &d->ps)))
        return false;

    D3D11_BUFFER_DESC bd{ sizeof(PanelCB), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE };
    if (FAILED(d->dev->CreateBuffer(&bd, nullptr, &d->cb))) return false;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    d->dev->CreateSamplerState(&sd, &d->sampler);

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d->d2d))) ||
        FAILED(d->d2d->CreateDevice(d->dxgiDev.Get(), &d->d2dDev)) ||
        FAILED(d->d2dDev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d->dc)) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(d->dw.GetAddressOf()))))
        return false;
    d->dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    d->dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &d->brush);

    auto mkF = [&](const wchar_t* fam, float sz, DWRITE_FONT_WEIGHT w, ComPtr<IDWriteTextFormat>& out)
    {
        d->dw->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sz, L"en-us", &out);
        if (out) { out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); }
    };
    mkF(L"Segoe UI Variable Display", 21.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, d->fTitle);
    mkF(L"Segoe UI Variable Text", 13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, d->fSemi);
    mkF(L"Segoe UI Variable Text", 13.0f, DWRITE_FONT_WEIGHT_REGULAR, d->fBody);
    mkF(L"Segoe UI Variable Text", 11.5f, DWRITE_FONT_WEIGHT_REGULAR, d->fSmall);
    mkF(L"Segoe Fluent Icons", 12.0f, DWRITE_FONT_WEIGHT_REGULAR, d->fGlyph);
    if (d->fGlyph) d->fGlyph->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);

    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d->wic))))
    {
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
                    SUCCEEDED(d->wic->CreateStream(&stream)) &&
                    SUCCEEDED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<void*>(data)), sz)) &&
                    SUCCEEDED(d->wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &dec)) &&
                    SUCCEEDED(dec->GetFrame(0, &frame)) &&
                    SUCCEEDED(d->wic->CreateFormatConverter(&conv)) &&
                    SUCCEEDED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
                {
                    d->dc->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &d->logoBmp);
                }
            }
        }
    }
    return true;
}

void GlassPanel::Resize(UINT physW, UINT physH, float scale)
{
    m_scale = scale;
    if (!m_impl || (m_w == physW && m_h == physH && m_impl->swap)) return;
    m_w = physW; m_h = physH;
    auto* d = m_impl;
    if (!d->swap)
    {
        DXGI_SWAP_CHAIN_DESC1 sc{};
        sc.Width = physW; sc.Height = physH;
        sc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sc.SampleDesc.Count = 1;
        sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sc.BufferCount = 2;
        sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        sc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        if (SUCCEEDED(d->factory->CreateSwapChainForComposition(d->dev.Get(), &sc, nullptr, &d->swap)))
        {
            d->visual->SetContent(d->swap.Get());
            d->dcomp->Commit();
        }
    }
    else
    {
        d->dc->SetTarget(nullptr);
        d->swap->ResizeBuffers(2, physW, physH, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
    }
}

void GlassPanel::CaptureBackdrop()
{
    if (!m_hwnd || !m_impl) return;
    RECT wr{};
    GetWindowRect(m_hwnd, &wr);
    HMONITOR mon = MonitorFromRect(&wr, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    const LONG m = 64;
    RECT cap{ std::max<LONG>(mi.rcMonitor.left, wr.left - m), std::max<LONG>(mi.rcMonitor.top, wr.top - m),
              std::min<LONG>(mi.rcMonitor.right, wr.right + m), std::min<LONG>(mi.rcMonitor.bottom, wr.bottom + m) };
    const int w = cap.right - cap.left;
    const int h = cap.bottom - cap.top;
    if (w <= 0 || h <= 0) return;

    HDC scr = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(scr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib && bits)
    {
        HGDIOBJ old = SelectObject(mem, dib);
        if (BitBlt(mem, 0, 0, w, h, scr, cap.left, cap.top, SRCCOPY | CAPTUREBLT))
        {
            auto* d = m_impl;
            if (!d->snapTex || static_cast<UINT>(w) != d->snapW || static_cast<UINT>(h) != d->snapH)
            {
                d->snapSrv.Reset(); d->snapTex.Reset();
                D3D11_TEXTURE2D_DESC td{ static_cast<UINT>(w), static_cast<UINT>(h), 0, 1, DXGI_FORMAT_B8G8R8A8_UNORM,
                    {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, D3D11_RESOURCE_MISC_GENERATE_MIPS };
                if (SUCCEEDED(d->dev->CreateTexture2D(&td, nullptr, &d->snapTex)))
                    d->dev->CreateShaderResourceView(d->snapTex.Get(), nullptr, &d->snapSrv);
                d->snapW = static_cast<UINT>(w); d->snapH = static_cast<UINT>(h);
            }
            if (d->snapTex && d->snapSrv)
            {
                d->ctx->UpdateSubresource(d->snapTex.Get(), 0, nullptr, bits, w * 4, 0);
                d->ctx->GenerateMips(d->snapSrv.Get());
            }
            const auto* px = static_cast<const uint8_t*>(bits);
            double sum = 0.0; int cnt = 0;
            for (int yy = h / 16; yy < h; yy += std::max(1, h / 10))
                for (int xx = w / 16; xx < w; xx += std::max(1, w / 10))
                {
                    const uint8_t* p = px + (yy * w + xx) * 4;
                    sum += 0.2126 * (p[2] / 255.0) + 0.7152 * (p[1] / 255.0) + 0.0722 * (p[0] / 255.0);
                    ++cnt;
                }
            d->snapLuma = cnt > 0 ? static_cast<float>(sum / cnt) : 0.0f;
            m_capRect = cap;
            m_snapOrigin = { wr.left - cap.left, wr.top - cap.top };
        }
        SelectObject(mem, old);
    }
    if (dib) DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(nullptr, scr);
}

void GlassPanel::Render()
{
    auto* d = m_impl;
    if (!d || !d->swap || !d->snapSrv) return;

    ComPtr<ID3D11Texture2D> back;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(d->swap->GetBuffer(0, IID_PPV_ARGS(&back))) ||
        FAILED(d->dev->CreateRenderTargetView(back.Get(), nullptr, &rtv)))
        return;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(d->ctx->Map(d->cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        auto* cb = static_cast<PanelCB*>(mapped.pData);
        const float s = m_scale;
        cb->panel[0] = kPad * s; cb->panel[1] = kPad * s; cb->panel[2] = kPW * s; cb->panel[3] = kPH * s;
        cb->snapSize[0] = static_cast<float>(d->snapW); cb->snapSize[1] = static_cast<float>(d->snapH);
        cb->winSize[0] = static_cast<float>(m_w); cb->winSize[1] = static_cast<float>(m_h);
        cb->misc[0] = kRad * s; cb->misc[1] = 36.0f * s; cb->misc[2] = 22.0f * s; cb->misc[3] = 0.12f;
        cb->snapOrigin[0] = static_cast<float>(m_snapOrigin.x); cb->snapOrigin[1] = static_cast<float>(m_snapOrigin.y);
        cb->pad2[0] = s; cb->pad2[1] = 0.0f;
        d->ctx->Unmap(d->cb.Get(), 0);
    }

    const float clr[4] = { 0, 0, 0, 0 };
    d->ctx->ClearRenderTargetView(rtv.Get(), clr);
    D3D11_VIEWPORT vp{ 0, 0, static_cast<float>(m_w), static_cast<float>(m_h), 0, 1 };
    d->ctx->RSSetViewports(1, &vp);
    d->ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    d->ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    d->ctx->VSSetShader(d->vs.Get(), nullptr, 0);
    d->ctx->PSSetShader(d->ps.Get(), nullptr, 0);
    d->ctx->PSSetConstantBuffers(0, 1, d->cb.GetAddressOf());
    d->ctx->PSSetShaderResources(0, 1, d->snapSrv.GetAddressOf());
    d->ctx->PSSetSamplers(0, 1, d->sampler.GetAddressOf());
    d->ctx->Draw(3, 0);
    ID3D11ShaderResourceView* nullSrv[1] = { nullptr };
    d->ctx->PSSetShaderResources(0, 1, nullSrv);
    d->ctx->OMSetRenderTargets(0, nullptr, nullptr);

    ComPtr<IDXGISurface> surf;
    ComPtr<ID2D1Bitmap1> target;
    if (SUCCEEDED(back.As(&surf)))
    {
        const float dpi = 96.0f * m_scale;
        const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
        if (SUCCEEDED(d->dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &target)))
        {
            d->dc->SetDpi(dpi, dpi);
            d->dc->SetTarget(target.Get());
            d->dc->BeginDraw();
            d->dc->SetTransform(D2D1::Matrix3x2F::Translation(kPad, kPad));

            const PanelState st = m_cb.getState ? m_cb.getState() : PanelState{};
            const float bright = std::clamp((d->snapLuma - 0.42f) / 0.45f, 0.0f, 1.0f);
            const D2D1_COLOR_F halo = bright > 0.0f ? D2D1::ColorF(0.06f, 0.08f, 0.14f, 0.24f * bright) : D2D1::ColorF(0, 0, 0, 0);
            const D2D1_COLOR_F white = D2D1::ColorF(1, 1, 1, 1);
            const D2D1_COLOR_F muted = D2D1::ColorF(1, 1, 1, 0.85f);
            const D2D1_COLOR_F mint  = D2D1::ColorF(0.38f, 0.85f, 0.62f, 1.0f);
            const D2D1_COLOR_F amber = D2D1::ColorF(1.0f, 0.72f, 0.38f, 1.0f);

            auto fillRR = [&](const R& r, float rad, D2D1_COLOR_F c) {
                d->brush->SetColor(c);
                d->dc->FillRoundedRectangle(D2D1::RoundedRect(Rf(r), rad, rad), d->brush.Get());
            };
            auto strokeRR = [&](const R& r, float rad, D2D1_COLOR_F c, float w = 1.0f) {
                d->brush->SetColor(c);
                d->dc->DrawRoundedRectangle(D2D1::RoundedRect(Rf(r), rad, rad), d->brush.Get(), w);
            };
            auto drawText = [&](const wchar_t* txt, IDWriteTextFormat* f, const R& r, D2D1_COLOR_F c, DWRITE_TEXT_ALIGNMENT al = DWRITE_TEXT_ALIGNMENT_LEADING) {
                if (!f) return;
                f->SetTextAlignment(al);
                const UINT32 len = static_cast<UINT32>(wcslen(txt));
                if (halo.a > 0.0f)
                {
                    d->brush->SetColor(halo);
                    static const float off[4][2] = { {0.8f,0},{-0.8f,0},{0,0.8f},{0,-0.8f} };
                    for (const auto& o : off)
                        d->dc->DrawText(txt, len, f, Rf({ r.x + o[0], r.y + o[1], r.w, r.h }), d->brush.Get());
                }
                d->brush->SetColor(c);
                d->dc->DrawText(txt, len, f, Rf(r), d->brush.Get());
            };

            // Header
            if (d->logoBmp)
            {
                const D2D1_RECT_F ldst = D2D1::RectF(18, 18, 50, 50);
                d->dc->DrawBitmap(d->logoBmp.Get(), &ldst);
            }
            drawText(L"GlassOS", d->fTitle.Get(), { 56, 15, 160, 28 }, white);
            drawText(L"Liquid Glass Taskbar & Start Menu", d->fSmall.Get(), { 56, 42, 280, 18 }, muted);

            // Close button (X)
            const R cbRect = ItemRect(7);
            fillRR(cbRect, 14.0f, D2D1::ColorF(1, 1, 1, m_hover == 7 ? 0.28f : 0.12f));
            strokeRR(cbRect, 14.0f, D2D1::ColorF(1, 1, 1, 0.35f));
            drawText(L"\uE711", d->fGlyph.Get(), cbRect, white, DWRITE_TEXT_ALIGNMENT_CENTER);

            // 4 Glass Toggle Rows
            const wchar_t* labels[4] = {
                L"Taskbar Liquid Glass",
                L"Liquid Start Menu (Win key & Start)",
                L"Center Dock Taskbar Icons",
                L"Start GlassOS with Windows"
            };
            const bool vals[4] = { st.barGlass, st.startMenu, st.centerDock, st.autoStart };
            for (int i = 0; i < 4; ++i)
            {
                const R r = ItemRect(i);
                const bool h = (m_hover == i);
                fillRR(r, 16.0f, D2D1::ColorF(1, 1, 1, h ? 0.20f : 0.10f));
                strokeRR(r, 16.0f, D2D1::ColorF(1, 1, 1, h ? 0.48f : 0.22f));
                drawText(labels[i], d->fSemi.Get(), { r.x + 14, r.y, r.w - 76, r.h }, white);

                const R sw{ r.x + r.w - 56, r.y + 9, 42, 22 };
                fillRR(sw, 11.0f, vals[i] ? st.accent : D2D1::ColorF(1, 1, 1, 0.20f));
                strokeRR(sw, 11.0f, D2D1::ColorF(1, 1, 1, 0.45f));
                const R knob{ vals[i] ? (sw.x + sw.w - 19) : (sw.x + 3), sw.y + 3, 16, 16 };
                fillRR(knob, 8.0f, white);
            }

            // Taskbar Auto-Hide Tutorial Glass Card
            const R tut{ 20, 256, 420, 118 };
            fillRR(tut, 20.0f, D2D1::ColorF(1, 1, 1, 0.10f));
            strokeRR(tut, 20.0f, D2D1::ColorF(1, 1, 1, 0.28f));
            fillRR({ tut.x + 14, tut.y + 15, 8, 8 }, 4.0f, st.autoHideActive ? mint : amber);
            drawText(st.autoHideActive ? L"Taskbar Auto-Hide: Enabled" : L"Setup: Enable \"Automatically hide the taskbar\"",
                d->fSemi.Get(), { tut.x + 28, tut.y + 8, tut.w - 40, 22 }, white);
            drawText(L"1. Click Open Taskbar Settings   2. Expand Taskbar behaviors", d->fSmall.Get(), { tut.x + 14, tut.y + 32, tut.w - 28, 18 }, muted);
            drawText(L"3. Check \"Automatically hide the taskbar\" for best look.", d->fSmall.Get(), { tut.x + 14, tut.y + 50, tut.w - 28, 18 }, muted);

            const R tbBtn = ItemRect(4);
            fillRR(tbBtn, 14.0f, D2D1::ColorF(1, 1, 1, m_hover == 4 ? 0.28f : 0.16f));
            strokeRR(tbBtn, 14.0f, D2D1::ColorF(1, 1, 1, 0.45f));
            drawText(L"Open Taskbar Settings", d->fSemi.Get(), tbBtn, white, DWRITE_TEXT_ALIGNMENT_CENTER);

            // Bottom Action Buttons
            const R openBtn = ItemRect(5);
            fillRR(openBtn, 18.0f, m_hover == 5 ? D2D1::ColorF(std::min(1.0f, st.accent.r + 0.1f), std::min(1.0f, st.accent.g + 0.1f), std::min(1.0f, st.accent.b + 0.1f), 1) : st.accent);
            strokeRR(openBtn, 18.0f, D2D1::ColorF(1, 1, 1, 0.55f));
            drawText(L"Open Start Menu", d->fSemi.Get(), openBtn, white, DWRITE_TEXT_ALIGNMENT_CENTER);

            const R hideBtn = ItemRect(6);
            fillRR(hideBtn, 18.0f, D2D1::ColorF(1, 1, 1, m_hover == 6 ? 0.28f : 0.14f));
            strokeRR(hideBtn, 18.0f, D2D1::ColorF(1, 1, 1, 0.42f));
            drawText(L"Hide to Tray", d->fSemi.Get(), hideBtn, white, DWRITE_TEXT_ALIGNMENT_CENTER);

            d->dc->EndDraw();
            d->dc->SetTarget(nullptr);
        }
    }
    d->swap->Present(0, 0);
}

int GlassPanel::HitTest(float x, float y) const
{
    for (int i = 0; i <= 7; ++i)
    {
        if (ItemRect(i).Hit(x, y)) return i;
    }
    return -1;
}

LRESULT CALLBACK GlassPanel::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    auto* self = reinterpret_cast<GlassPanel*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE)
    {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg)
    {
    case WM_MOUSEMOVE:
    {
        if (!self->m_tracking)
        {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            self->m_tracking = true;
        }
        const float x = GET_X_LPARAM(lp) / self->m_scale - kPad;
        const float y = GET_Y_LPARAM(lp) / self->m_scale - kPad;
        const int h = self->HitTest(x, y);
        if (h != self->m_hover) { self->m_hover = h; self->Render(); }
        return 0;
    }
    case WM_MOUSELEAVE:
        self->m_tracking = false;
        if (self->m_hover != -1) { self->m_hover = -1; self->Render(); }
        return 0;

    case WM_LBUTTONDOWN:
    {
        const float x = GET_X_LPARAM(lp) / self->m_scale - kPad;
        const float y = GET_Y_LPARAM(lp) / self->m_scale - kPad;
        if (self->HitTest(x, y) == -1 && y >= 0 && y < 70 && x >= 0 && x < kPW)
        {
            ReleaseCapture();
            SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        }
        return 0;
    }

    case WM_LBUTTONUP:
    {
        const float x = GET_X_LPARAM(lp) / self->m_scale - kPad;
        const float y = GET_Y_LPARAM(lp) / self->m_scale - kPad;
        const int hit = self->HitTest(x, y);
        switch (hit)
        {
        case 0: if (self->m_cb.onToggleBar) self->m_cb.onToggleBar(); break;
        case 1: if (self->m_cb.onToggleStart) self->m_cb.onToggleStart(); break;
        case 2: if (self->m_cb.onToggleDock) self->m_cb.onToggleDock(); break;
        case 3: if (self->m_cb.onToggleBoot) self->m_cb.onToggleBoot(); break;
        case 4: if (self->m_cb.onOpenTaskbarSettings) self->m_cb.onOpenTaskbarSettings(); break;
        case 5: if (self->m_cb.onOpenStartMenu) self->m_cb.onOpenStartMenu(); break;
        case 6:
        case 7: ShowWindow(hwnd, SW_HIDE); return 0;
        default: return 0;
        }
        self->Render();
        return 0;
    }

    case WM_EXITSIZEMOVE:
        self->CaptureBackdrop();
        self->Render();
        return 0;

    case WM_CLOSE:
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace lstart
