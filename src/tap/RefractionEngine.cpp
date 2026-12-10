#include "RefractionEngine.h"

#include <winrt/Windows.UI.Core.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dxgi1_3.h>
#include <d3dcompiler.h>
#include <windows.ui.xaml.media.dxinterop.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace shellix
{

namespace
{

void LensLog(const wchar_t* fmt, ...)
{
    wchar_t tempPath[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempPath);
    const std::wstring logPath = std::wstring(tempPath) + L"SHELLIX_TAP.log";

    FILE* f = nullptr;
    if (_wfopen_s(&f, logPath.c_str(), L"a") == 0 && f)
    {
        va_list args;
        va_start(args, fmt);
        vfwprintf(f, fmt, args);
        va_end(args);
        fwprintf(f, L"\n");
        fclose(f);
    }
}

constexpr char kShaderSource[] = R"(
Texture2D    ScreenTex : register(t0);
SamplerState LinearSampler : register(s0);

cbuffer LensParams : register(b0)
{
    float4 PillRect;     // x, y, width, height (physical screen px)
    float2 ScreenSize;   // full monitor width, height (physical px)
    float  CornerRadius; // physical px
    float  BevelWidth;   // physical px (~12px)
    float  RefractScale; // physical px (~20px)
    float  TintAlpha;
    float  TintDark;
    float  AdaptDim; // 1 = taskbar text is white, so dim bright backgrounds
};

struct VSOut
{
    float4 Pos : SV_Position;
    float2 UV  : TEXCOORD0;
};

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
    const float eps = 1.0;
    float dx = sdRoundedBox(p + float2(eps, 0.0), b, r) - sdRoundedBox(p - float2(eps, 0.0), b, r);
    float dy = sdRoundedBox(p + float2(0.0, eps), b, r) - sdRoundedBox(p - float2(0.0, eps), b, r);
    float2 g = float2(dx, dy);
    float len = length(g);
    return (len > 1e-4) ? (g / len) : float2(0.0, 0.0);
}

float4 PSMain(VSOut input) : SV_Target
{
    float2 localPx = input.UV * PillRect.zw;
    float2 halfSize = PillRect.zw * 0.5;
    float2 p = localPx - halfSize;
    float r = min(CornerRadius, min(halfSize.x, halfSize.y));

    float dist = sdRoundedBox(p, halfSize, r);
    float coverage = saturate(0.5 - dist); // 1px anti-aliased edge
    if (coverage <= 0.0)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float2 normal = calcNormal(p, halfSize, r);
    float bevel = max(min(BevelWidth, min(halfSize.x, halfSize.y) * 0.7), 1.0); // keep a clear body
    float x = clamp(-dist / bevel, 0.02, 1.0); // 0 = rim, 1 = flat centre
    float edgeT = 1.0 - saturate(-dist / bevel);

    // Curved bevel: strongest bend at the rim, easing out smoothly into the flat body.
    // Tuned by eye so the distortion stays visible across the whole bevel.
    float bend = pow(1.0 - x, 2.0) * min(RefractScale, bevel * 0.9);

    // Bend toward the centre at the rim, plus a slight magnification of the body
    float2 magnify = -clamp(p, -halfSize.y, halfSize.y) * 0.08;
    float2 offset = -normal * bend + magnify;
    float2 basePx = PillRect.xy + localPx;
    float2 uvR = clamp((basePx + offset * 0.96) / ScreenSize, 0.001, 0.999);
    float2 uvG = clamp((basePx + offset) / ScreenSize, 0.001, 0.999);
    float2 uvB = clamp((basePx + offset * 1.04) / ScreenSize, 0.001, 0.999);

    float3 color;
    color.r = ScreenTex.SampleLevel(LinearSampler, uvR, 0).r;
    color.g = ScreenTex.SampleLevel(LinearSampler, uvG, 0).g;
    color.b = ScreenTex.SampleLevel(LinearSampler, uvB, 0).b;

    float3 tint = (TintDark > 0.5) ? float3(20.0, 24.0, 32.0) / 255.0
                                   : float3(245.0, 250.0, 255.0) / 255.0;
    color = lerp(color, tint, TintAlpha);

    // Keep white text readable: measure the brightness around this pixel (wide, so the
    // dimming changes smoothly and the detail behind stays sharp), then dim if bright
    float luma = 0.0;
    for (int sy = -1; sy <= 1; ++sy)
    {
        for (int sx = -2; sx <= 2; ++sx)
        {
            float2 uv = clamp((basePx + float2(sx, sy) * RefractScale * 0.6) / ScreenSize, 0.001, 0.999);
            luma += dot(ScreenTex.SampleLevel(LinearSampler, uv, 0).rgb, float3(0.2126, 0.7152, 0.0722));
        }
    }
    luma /= 15.0;
    float dim = AdaptDim * smoothstep(0.45, 0.90, luma) * 0.60; // 0.60 = strongest dimming
    color = lerp(color, float3(20.0, 24.0, 32.0) / 255.0, dim);

    // Light from the top-left, leaving through the bottom-right
    float lit = pow(abs(dot(normal, float2(-0.707, -0.707))), 3.0);
    float depth = -dist;
    float scale = RefractScale / 30.0; // follows display scaling
    float edgeLine = exp(-pow((depth - 1.2 * scale) / (1.1 * scale), 2.0));
    float glow = pow(edgeT, 4.0);

    color *= 1.0 - 0.18 * glow * (1.0 - lit);          // soft dark contour
    color += edgeLine * (0.07 + 0.62 * lit);           // thin bright rim
    color += glow * (0.01 + 0.16 * lit);               // inner glow

    // Opaque inside: no unrefracted background showing through as a double image
    return float4(saturate(color) * coverage, coverage);
}
)";

struct alignas(16) LensParamsCB
{
    float pillRect[4];
    float screenSize[2];
    float cornerRadius;
    float bevelWidth;
    float refractScale;
    float tintAlpha;
    float tintDark;
    float adaptDim;
};

} // namespace

RefractionEngine::~RefractionEngine()
{
    Stop();
}

const wchar_t* RefractionEngine::WindowClass(LensId id)
{
    return id == LensId::Taskbar ? L"Shell_TrayWnd" : L"TopLevelWindowForOverflowXamlIsland";
}

winrt::Windows::UI::Xaml::Controls::SwapChainPanel RefractionEngine::GetOrCreatePanel(LensId id)
{
    winrt::Windows::UI::Xaml::Controls::SwapChainPanel panel{ nullptr };
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Lens& lens = m_lenses[static_cast<int>(id)];
        if (!lens.panel)
        {
            lens.panel = winrt::Windows::UI::Xaml::Controls::SwapChainPanel();
            lens.panel.IsHitTestVisible(false);
        }
        panel = lens.panel;
    }

    if (!m_running.exchange(true))
    {
        if (m_thread.joinable())
        {
            m_thread.join(); // previous thread exited after a failed start
        }
        m_stop.store(false);
        if (!m_wakeEvent)
        {
            m_wakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        }
        m_thread = std::thread(&RefractionEngine::RenderThreadProc, this);
    }

    return panel;
}

void RefractionEngine::UpdatePillRect(LensId id, const PillScreenRect& rect)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Lens& lens = m_lenses[static_cast<int>(id)];
        lens.rect = rect;
        lens.dirty = true;
    }
    if (m_wakeEvent)
    {
        SetEvent(m_wakeEvent);
    }
}

void RefractionEngine::Stop()
{
    m_stop.store(true);
    if (m_wakeEvent)
    {
        SetEvent(m_wakeEvent);
    }
    if (m_thread.joinable())
    {
        m_thread.join();
    }
    if (m_wakeEvent)
    {
        CloseHandle(m_wakeEvent);
        m_wakeEvent = nullptr;
    }
    m_running.store(false);

    for (Lens& lens : m_lenses)
    {
        if (lens.panel)
        {
            try
            {
                if (auto native = lens.panel.try_as<ISwapChainPanelNative>())
                {
                    native->SetSwapChain(nullptr);
                }
            }
            catch (...)
            {
            }
        }
        lens = Lens{};
    }
}

void RefractionEngine::RenderThreadProc()
{
    D3D_FEATURE_LEVEL featureLevel{};
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (FAILED(D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            flags,
            nullptr,
            0,
            D3D11_SDK_VERSION,
            &device,
            &featureLevel,
            &context)))
    {
        LensLog(L"Lens: D3D11 device creation failed");
        m_running.store(false);
        return;
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIOutput> output;
    ComPtr<IDXGIOutput1> output1;
    ComPtr<IDXGIOutputDuplication> duplication;
    ComPtr<IDXGIFactory2> dxgiFactory;

    if (FAILED(device.As(&dxgiDevice)) ||
        FAILED(dxgiDevice->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&dxgiFactory))) ||
        FAILED(adapter->EnumOutputs(0, &output)) ||
        FAILED(output.As(&output1)))
    {
        LensLog(L"Lens: DXGI output unavailable");
        m_running.store(false);
        return;
    }

    DXGI_OUTPUT_DESC outputDesc{};
    output->GetDesc(&outputDesc);

    DXGI_OUTDUPL_DESC duplDesc{};
    float screenW = static_cast<float>(std::max<LONG>(1, outputDesc.DesktopCoordinates.right - outputDesc.DesktopCoordinates.left));
    float screenH = static_cast<float>(std::max<LONG>(1, outputDesc.DesktopCoordinates.bottom - outputDesc.DesktopCoordinates.top));
    bool useBitBlt = FAILED(output1->DuplicateOutput(device.Get(), &duplication));
    if (!useBitBlt && duplication)
    {
        duplication->GetDesc(&duplDesc);
        screenW = static_cast<float>(duplDesc.ModeDesc.Width);
        screenH = static_cast<float>(duplDesc.ModeDesc.Height);
    }
    else
    {
        LensLog(L"Lens: DuplicateOutput unavailable, using BitBlt capture fallback");
    }

    // Compile VS & PS
    ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
    if (FAILED(D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, nullptr, nullptr, nullptr, "VSMain", "vs_5_0", 0, 0, &vsBlob, &errBlob)) ||
        FAILED(D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, nullptr, nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &psBlob, &errBlob)))
    {
        LensLog(L"Lens: shader compile failed: %hs",
            errBlob ? static_cast<const char*>(errBlob->GetBufferPointer()) : "no details");
        m_running.store(false);
        return;
    }

    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    if (FAILED(device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs)) ||
        FAILED(device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps)))
    {
        m_running.store(false);
        return;
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(LensParamsCB);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ComPtr<ID3D11Buffer> cb;
    device->CreateBuffer(&cbDesc, nullptr, &cb);

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    ComPtr<ID3D11SamplerState> sampler;
    device->CreateSamplerState(&sampDesc, &sampler);

    ComPtr<ID3D11Texture2D> screenCopyTex;
    ComPtr<ID3D11ShaderResourceView> screenSrv;

    struct Target
    {
        ComPtr<IDXGISwapChain1> swapChain;
        ComPtr<ID3D11RenderTargetView> rtv;
        uint32_t width = 0;
        uint32_t height = 0;
        float scale = 0.0f;
        HWND excluded = nullptr;
        POINT origin{};
        bool visible = false;
        bool pending = true;
    };
    // Keeps lensed windows out of the captured frame, otherwise a lens refracts its own
    // output. Needs Windows 10 2004+. Side effect: those windows are also missing from
    // screenshots, recordings and screen sharing while this is active.
    struct Targets
    {
        Target items[kLensCount];
        ~Targets()
        {
            for (Target& t : items)
            {
                if (t.excluded)
                {
                    SetWindowDisplayAffinity(t.excluded, WDA_NONE);
                }
            }
        }
    } targets;

    while (!m_stop.load())
    {
        // Re-create duplication after a mode change or access loss (unless using BitBlt fallback)
        if (!useBitBlt && !duplication)
        {
            if (FAILED(output1->DuplicateOutput(device.Get(), &duplication)))
            {
                useBitBlt = true;
                LensLog(L"Lens: switched to BitBlt capture fallback");
            }
            else
            {
                duplication->GetDesc(&duplDesc);
                screenW = static_cast<float>(duplDesc.ModeDesc.Width);
                screenH = static_cast<float>(duplDesc.ModeDesc.Height);
                output->GetDesc(&outputDesc);
                screenSrv.Reset();
                screenCopyTex.Reset();
            }
        }

        // Exclude each host window before capturing
        HWND hosts[kLensCount]{};
        for (int i = 0; i < kLensCount; ++i)
        {
            hosts[i] = FindWindowW(WindowClass(static_cast<LensId>(i)), nullptr);
            bool hasLens = false;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                hasLens = static_cast<bool>(m_lenses[i].panel);
            }
            if (hasLens && hosts[i] && hosts[i] != targets.items[i].excluded)
            {
                if (SetWindowDisplayAffinity(hosts[i], 0x00000011 /* WDA_EXCLUDEFROMCAPTURE */))
                {
                    targets.items[i].excluded = hosts[i];
                    LensLog(L"Lens %d: window excluded from capture", i);
                }
            }
        }

        bool anyDirty = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (int i = 0; i < kLensCount; ++i)
            {
                if (m_lenses[i].dirty || targets.items[i].pending)
                {
                    anyDirty = true;
                    break;
                }
            }
        }

        bool newFrame = false;
        if (!useBitBlt && duplication)
        {
            DXGI_OUTDUPL_FRAME_INFO frameInfo{};
            ComPtr<IDXGIResource> desktopRes;
            const HRESULT hrAcq = duplication->AcquireNextFrame(anyDirty ? 0 : 16, &frameInfo, &desktopRes);
            if (SUCCEEDED(hrAcq))
            {
                ComPtr<ID3D11Texture2D> desktopTex;
                if (SUCCEEDED(desktopRes.As(&desktopTex)))
                {
                    if (!screenCopyTex)
                    {
                        D3D11_TEXTURE2D_DESC desc{};
                        desktopTex->GetDesc(&desc);
                        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                        desc.MiscFlags = 0;
                        desc.Usage = D3D11_USAGE_DEFAULT;
                        if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &screenCopyTex)))
                        {
                            device->CreateShaderResourceView(screenCopyTex.Get(), nullptr, &screenSrv);
                        }
                    }
                    if (screenCopyTex)
                    {
                        context->CopyResource(screenCopyTex.Get(), desktopTex.Get());
                        newFrame = true;
                    }
                }
                duplication->ReleaseFrame();
            }
            else if (hrAcq != DXGI_ERROR_WAIT_TIMEOUT)
            {
                duplication.Reset();
                continue;
            }
        }
        else
        {
            // BitBlt capture fallback when DXGI Desktop Duplication is unavailable
            const UINT bw = static_cast<UINT>(screenW);
            const UINT bh = static_cast<UINT>(screenH);
            if (!screenCopyTex)
            {
                D3D11_TEXTURE2D_DESC desc{ bw, bh, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0},
                    D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
                if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &screenCopyTex)))
                {
                    device->CreateShaderResourceView(screenCopyTex.Get(), nullptr, &screenSrv);
                }
            }
            if (screenCopyTex && anyDirty)
            {
                HDC scr = GetDC(nullptr);
                HDC mem = CreateCompatibleDC(scr);
                BITMAPINFO bi{};
                bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bi.bmiHeader.biWidth = static_cast<LONG>(bw);
                bi.bmiHeader.biHeight = -static_cast<LONG>(bh);
                bi.bmiHeader.biPlanes = 1;
                bi.bmiHeader.biBitCount = 32;
                bi.bmiHeader.biCompression = BI_RGB;
                void* bits = nullptr;
                HBITMAP dib = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
                if (dib && bits)
                {
                    HGDIOBJ old = SelectObject(mem, dib);
                    if (BitBlt(mem, 0, 0, static_cast<int>(bw), static_cast<int>(bh), scr,
                        outputDesc.DesktopCoordinates.left, outputDesc.DesktopCoordinates.top, SRCCOPY))
                    {
                        context->UpdateSubresource(screenCopyTex.Get(), 0, nullptr, bits, bw * 4, 0);
                        newFrame = true;
                    }
                    SelectObject(mem, old);
                }
                if (dib) DeleteObject(dib);
                DeleteDC(mem);
                ReleaseDC(nullptr, scr);
            }
            if (!anyDirty && m_wakeEvent)
            {
                WaitForSingleObject(m_wakeEvent, 16);
            }
            else if (!anyDirty)
            {
                Sleep(16);
            }
        }

        for (int i = 0; i < kLensCount; ++i)
        {
            Target& target = targets.items[i];
            PillScreenRect rect{};
            winrt::Windows::UI::Xaml::Controls::SwapChainPanel panel{ nullptr };
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                rect = m_lenses[i].rect;
                panel = m_lenses[i].panel;
                target.pending = target.pending || m_lenses[i].dirty;
                m_lenses[i].dirty = false;
            }
            target.pending = target.pending || newFrame;

            const bool visible = hosts[i] && IsWindowVisible(hosts[i]);
            POINT origin{};
            if (visible)
            {
                ClientToScreen(hosts[i], &origin);
            }
            // Redraw when the window opens or slides
            if (visible != target.visible || origin.x != target.origin.x || origin.y != target.origin.y)
            {
                target.pending = true;
                target.visible = visible;
                target.origin = origin;
            }

            if (!panel || rect.width < 16.0f || rect.height < 16.0f)
            {
                continue;
            }

            const uint32_t w = static_cast<uint32_t>(std::round(rect.width));
            const uint32_t hgt = static_cast<uint32_t>(std::round(rect.height));

            if (!target.swapChain || target.width != w || target.height != hgt || target.scale != rect.dpiScale)
            {
                target.rtv.Reset();
                context->OMSetRenderTargets(0, nullptr, nullptr);

                const bool created = !target.swapChain;
                if (created)
                {
                    DXGI_SWAP_CHAIN_DESC1 scDesc{};
                    scDesc.Width = w;
                    scDesc.Height = hgt;
                    scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                    scDesc.SampleDesc.Count = 1;
                    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                    scDesc.BufferCount = 2;
                    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
                    scDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
                    if (FAILED(dxgiFactory->CreateSwapChainForComposition(device.Get(), &scDesc, nullptr, &target.swapChain)))
                    {
                        continue;
                    }
                }
                else if (FAILED(target.swapChain->ResizeBuffers(2, w, hgt, DXGI_FORMAT_B8G8R8A8_UNORM, 0)))
                {
                    continue;
                }

                // Buffer is in physical pixels; SwapChainPanel lays it out in DIPs
                ComPtr<IDXGISwapChain2> swapChain2;
                if (SUCCEEDED(target.swapChain.As(&swapChain2)))
                {
                    DXGI_MATRIX_3X2_F transform{};
                    transform._11 = transform._22 = 1.0f / std::max(rect.dpiScale, 0.1f);
                    swapChain2->SetMatrixTransform(&transform);
                }

                ComPtr<ID3D11Texture2D> backBuf;
                if (SUCCEEDED(target.swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuf))))
                {
                    device->CreateRenderTargetView(backBuf.Get(), nullptr, &target.rtv);
                }
                target.width = w;
                target.height = hgt;
                target.scale = rect.dpiScale;

                if (created)
                {
                    LensLog(L"Lens %d: drawing %ux%u", i, w, hgt);
                    auto swapChain = target.swapChain;
                    panel.Dispatcher().RunAsync(
                        winrt::Windows::UI::Core::CoreDispatcherPriority::High,
                        [this, i, panel, swapChain]()
                        {
                            try
                            {
                                if (auto native = panel.try_as<ISwapChainPanelNative>())
                                {
                                    native->SetSwapChain(swapChain.Get());
                                    {
                                        std::lock_guard<std::mutex> lock(m_mutex);
                                        m_lenses[i].dirty = true;
                                    }
                                    if (m_wakeEvent)
                                    {
                                        SetEvent(m_wakeEvent);
                                    }
                                }
                            }
                            catch (...)
                            {
                            }
                        });
                }
            }

            if (!visible || !screenSrv || !target.pending || !target.rtv)
            {
                continue;
            }

            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            {
                continue;
            }
            auto* data = reinterpret_cast<LensParamsCB*>(mapped.pData);
            data->pillRect[0] = static_cast<float>(origin.x - outputDesc.DesktopCoordinates.left) + rect.x;
            data->pillRect[1] = static_cast<float>(origin.y - outputDesc.DesktopCoordinates.top) + rect.y;
            data->pillRect[2] = rect.width;
            data->pillRect[3] = rect.height;
            data->screenSize[0] = screenW;
            data->screenSize[1] = screenH;
            data->cornerRadius = rect.cornerRadius;
            data->bevelWidth = 24.0f * rect.dpiScale;   // curved edge width
            data->refractScale = 30.0f * rect.dpiScale; // glass thickness: higher = stronger bend
            data->tintAlpha = rect.tintOpacity;
            data->tintDark = rect.darkMode ? 1.0f : 0.0f;
            // Light Windows theme draws dark text, which must not get a darker backdrop
            DWORD lightTheme = 0;
            DWORD size = sizeof(lightTheme);
            RegGetValueW(HKEY_CURRENT_USER,
                L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &lightTheme, &size);
            data->adaptDim = lightTheme ? 0.0f : 1.0f;
            context->Unmap(cb.Get(), 0);

            const float clearColor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            context->ClearRenderTargetView(target.rtv.Get(), clearColor);

            D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(target.width), static_cast<float>(target.height), 0.0f, 1.0f };
            context->RSSetViewports(1, &vp);
            context->OMSetRenderTargets(1, target.rtv.GetAddressOf(), nullptr);
            context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            context->VSSetShader(vs.Get(), nullptr, 0);
            context->PSSetShader(ps.Get(), nullptr, 0);
            context->PSSetConstantBuffers(0, 1, cb.GetAddressOf());
            context->PSSetShaderResources(0, 1, screenSrv.GetAddressOf());
            context->PSSetSamplers(0, 1, sampler.GetAddressOf());
            context->Draw(3, 0);

            ID3D11ShaderResourceView* nullSrv[1] = { nullptr };
            context->PSSetShaderResources(0, 1, nullSrv);

            target.swapChain->Present(0, 0);
            target.pending = false;
        }
    }

    m_running.store(false);
}

} // namespace shellix
