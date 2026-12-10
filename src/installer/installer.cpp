#include <Windows.h>
#include <ShlObj.h>
#include <Shlwapi.h>
#include <TlHelp32.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <d2d1_1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wincodec.h>
#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <string>

using Microsoft::WRL::ComPtr;

namespace
{

constexpr float kPW = 460.0f;
constexpr float kPH = 368.0f;
constexpr float kPad = 24.0f;
constexpr float kWinW = kPW + 2.0f * kPad;
constexpr float kWinH = kPH + 2.0f * kPad;
constexpr float kRad = 30.0f;

constexpr char kSetupShader[] = R"(
Texture2D    Snap : register(t0);
SamplerState Smp  : register(s0);

cbuffer P : register(b0)
{
    float4 Panel;
    float2 SnapSize;
    float2 WinSize;
    float4 Misc;
    float2 SnapOrigin;
    float2 Pad2;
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

struct alignas(16) SetupCB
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

// Hit IDs: 0..2 toggles, 3 Install, 4 Cancel, 5 Close (X)
R ItemRect(int id)
{
    switch (id)
    {
    case 0: return { 20, 134, 420, 40 };
    case 1: return { 20, 178, 420, 40 };
    case 2: return { 20, 222, 420, 40 };
    case 3: return { 20, 312, 160, 36 };
    case 4: return { 308, 312, 132, 36 };
    case 5: return { 412, 20, 28, 28 };
    default: return {};
    }
}

struct App
{
    HWND hwnd = nullptr;
    float scale = 1.0f;
    UINT w = 0, h = 0;
    POINT snapOrigin{};
    int hover = -1;
    bool tracking = false;
    bool busy = false;
    bool optStartup = true;
    bool optDesktop = true;
    bool optLaunch = true;
    std::wstring installDir;
    std::wstring statusText = L"Ready to install.";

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
} g;

std::wstring GetKnownFolder(REFKNOWNFOLDERID id)
{
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p)
    {
        out = p;
        CoTaskMemFree(p);
    }
    return out;
}

void KillProcessByName(const wchar_t* name)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{ sizeof(pe) };
    if (Process32FirstW(snap, &pe))
    {
        do
        {
            if (_wcsicmp(pe.szExeFile, name) == 0)
            {
                if (HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID))
                {
                    TerminateProcess(h, 0);
                    WaitForSingleObject(h, 2000);
                    CloseHandle(h);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

bool ExtractResourceToFile(int resId, const std::wstring& destPath, bool preserveExisting, std::wstring& errOut)
{
    if (preserveExisting && GetFileAttributesW(destPath.c_str()) != INVALID_FILE_ATTRIBUTES)
    {
        return true;
    }
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(resId), RT_RCDATA);
    if (!res) { errOut = L"Missing resource for " + destPath; return false; }
    HGLOBAL loaded = LoadResource(nullptr, res);
    if (!loaded) { errOut = L"LoadResource failed for " + destPath; return false; }
    const DWORD size = SizeofResource(nullptr, res);
    const void* data = LockResource(loaded);
    if (!data || size == 0) { errOut = L"LockResource failed for " + destPath; return false; }

    if (GetFileAttributesW(destPath.c_str()) != INVALID_FILE_ATTRIBUTES)
    {
        if (!DeleteFileW(destPath.c_str()))
        {
            const std::wstring oldPath = destPath + L".old." + std::to_wstring(GetTickCount64());
            if (!MoveFileExW(destPath.c_str(), oldPath.c_str(), MOVEFILE_REPLACE_EXISTING))
            {
                errOut = L"Cannot replace locked file: " + destPath + L" (error " + std::to_wstring(GetLastError()) + L")";
                return false;
            }
        }
    }

    HANDLE f = CreateFileW(destPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
    {
        errOut = L"Cannot create file: " + destPath + L" (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    DWORD written = 0;
    const BOOL ok = WriteFile(f, data, size, &written, nullptr);
    const DWORD writeErr = ok ? 0 : GetLastError();
    CloseHandle(f);
    if (!ok || written != size)
    {
        errOut = L"Write failed: " + destPath + L" (error " + std::to_wstring(writeErr) + L")";
        return false;
    }
    return true;
}

bool CreateShortcut(const std::wstring& lnkPath, const std::wstring& targetPath, const std::wstring& workDir, const wchar_t* desc)
{
    IShellLinkW* psl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&psl)))) return false;
    psl->SetPath(targetPath.c_str());
    psl->SetWorkingDirectory(workDir.c_str());
    psl->SetDescription(desc);
    IPersistFile* ppf = nullptr;
    bool ok = false;
    if (SUCCEEDED(psl->QueryInterface(IID_PPV_ARGS(&ppf))))
    {
        ok = SUCCEEDED(ppf->Save(lnkPath.c_str(), TRUE));
        ppf->Release();
    }
    psl->Release();
    return ok;
}

void RunSchtasksSilent(const std::wstring& args)
{
    std::wstring cmd = L"schtasks.exe " + args;
    STARTUPINFOW si{ sizeof(si) };
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    {
        WaitForSingleObject(pi.hProcess, 3000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

void SetRegistryStartup(bool enable, const std::wstring& exePath)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) == ERROR_SUCCESS)
    {
        if (enable)
        {
            const std::wstring val = L"\"" + exePath + L"\"";
            RegSetValueExW(key, L"GlassOS", 0, REG_SZ, reinterpret_cast<const BYTE*>(val.c_str()),
                static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
            RunSchtasksSilent(L"/Create /TN \"GlassOS\" /TR \"\\\"" + exePath + L"\\\"\" /SC ONLOGON /RL LIMITED /F");
        }
        else
        {
            RegDeleteValueW(key, L"GlassOS");
            RunSchtasksSilent(L"/Delete /TN \"GlassOS\" /F");
        }
        RegCloseKey(key);
    }

    HKEY cfg = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\GlassOS", 0, nullptr, 0, KEY_WRITE, nullptr, &cfg, nullptr) == ERROR_SUCCESS)
    {
        DWORD val = 1;
        RegSetValueExW(cfg, L"StartupConfigured", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
        DWORD tut = 0;
        RegSetValueExW(cfg, L"TutorialShown", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&tut), sizeof(tut));
        RegCloseKey(cfg);
    }
}

void RegisterUninstaller(const std::wstring& dir, const std::wstring& uninstExe)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\GlassOS",
            0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    auto setStr = [&](const wchar_t* name, const std::wstring& val)
    {
        RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(val.c_str()),
            static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
    };
    setStr(L"DisplayName", L"GlassOS");
    setStr(L"Publisher", L"SHELLIX");
    setStr(L"DisplayVersion", L"1.0.0");
    setStr(L"InstallLocation", dir);
    setStr(L"DisplayIcon", dir + L"\\GlassOS.exe");
    setStr(L"UninstallString", L"\"" + uninstExe + L"\" /uninstall");
    DWORD noMod = 1;
    RegSetValueExW(key, L"NoModify", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&noMod), sizeof(noMod));
    RegSetValueExW(key, L"NoRepair", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&noMod), sizeof(noMod));
    RegCloseKey(key);
}

int RunUninstall()
{
    if (MessageBoxW(nullptr, L"Uninstall GlassOS completely from your computer?", L"GlassOS Uninstall",
            MB_YESNO | MB_ICONQUESTION) != IDYES)
        return 0;

    KillProcessByName(L"GlassOS.exe");
    KillProcessByName(L"LiquidBar.exe");
    KillProcessByName(L"LiquidStart.exe");

    // Restart ShellHost/Explorer so LiquidBarTAP.dll unloads completely and stock taskbar restores
    KillProcessByName(L"ShellHost.exe");
    KillProcessByName(L"explorer.exe");
    Sleep(400);

    // Ensure Explorer restarts if Windows didn't auto-restart it yet
    if (!FindWindowW(L"Shell_TrayWnd", nullptr))
    {
        ShellExecuteW(nullptr, L"open", L"explorer.exe", nullptr, nullptr, SW_SHOWNORMAL);
    }

    SetRegistryStartup(false, L"");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\GlassOS");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\GlassOS");

    const std::wstring programs = GetKnownFolder(FOLDERID_Programs);
    if (!programs.empty()) DeleteFileW((programs + L"\\GlassOS.lnk").c_str());
    const std::wstring desktop = GetKnownFolder(FOLDERID_Desktop);
    if (!desktop.empty()) DeleteFileW((desktop + L"\\GlassOS.lnk").c_str());

    // Clean up temp logs
    wchar_t tmp[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, tmp) > 0)
    {
        for (const wchar_t* log : { L"SHELLIX_Controller.log", L"SHELLIX_Start.log", L"SHELLIX_TAP.log", L"SHELLIX_Lens.log", L"SHELLIX_TREE.log" })
        {
            DeleteFileW((std::wstring(tmp) + log).c_str());
        }
    }

    MessageBoxW(nullptr, L"GlassOS has been completely uninstalled.", L"GlassOS Uninstall", MB_OK | MB_ICONINFORMATION);

    // Delete the entire install directory after Uninstall.exe exits
    const std::wstring dir = GetKnownFolder(FOLDERID_LocalAppData) + L"\\GlassOS";
    const std::wstring cmd = L"/c ping 127.0.0.1 -n 2 >nul & rmdir /s /q \"" + dir + L"\"";
    ShellExecuteW(nullptr, L"open", L"cmd.exe", cmd.c_str(), nullptr, SW_HIDE);
    return 0;
}

bool InitGraphics()
{
    D3D_FEATURE_LEVEL fl{};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &g.dev, &fl, &g.ctx)))
        return false;
    if (FAILED(g.dev.As(&g.dxgiDev))) return false;
    ComPtr<IDXGIAdapter> ad;
    if (FAILED(g.dxgiDev->GetAdapter(&ad)) || FAILED(ad->GetParent(IID_PPV_ARGS(&g.factory)))) return false;
    if (FAILED(DCompositionCreateDevice(g.dxgiDev.Get(), IID_PPV_ARGS(&g.dcomp))) ||
        FAILED(g.dcomp->CreateTargetForHwnd(g.hwnd, TRUE, &g.target)) ||
        FAILED(g.dcomp->CreateVisual(&g.visual)) ||
        FAILED(g.target->SetRoot(g.visual.Get())))
        return false;

    ComPtr<ID3DBlob> vsb, psb;
    if (FAILED(D3DCompile(kSetupShader, sizeof(kSetupShader) - 1, nullptr, nullptr, nullptr, "VSMain", "vs_5_0", 0, 0, &vsb, nullptr)) ||
        FAILED(D3DCompile(kSetupShader, sizeof(kSetupShader) - 1, nullptr, nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &psb, nullptr)))
        return false;
    if (FAILED(g.dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g.vs)) ||
        FAILED(g.dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g.ps)))
        return false;

    D3D11_BUFFER_DESC bd{ sizeof(SetupCB), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE };
    if (FAILED(g.dev->CreateBuffer(&bd, nullptr, &g.cb))) return false;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    g.dev->CreateSamplerState(&sd, &g.sampler);

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&g.d2d))) ||
        FAILED(g.d2d->CreateDevice(g.dxgiDev.Get(), &g.d2dDev)) ||
        FAILED(g.d2dDev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &g.dc)) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(g.dw.GetAddressOf()))))
        return false;
    g.dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    g.dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &g.brush);

    auto mkF = [&](const wchar_t* fam, float sz, DWRITE_FONT_WEIGHT w, ComPtr<IDWriteTextFormat>& out)
    {
        g.dw->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sz, L"en-us", &out);
        if (out) { out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); }
    };
    mkF(L"Segoe UI Variable Display", 21.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, g.fTitle);
    mkF(L"Segoe UI Variable Text", 13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, g.fSemi);
    mkF(L"Segoe UI Variable Text", 13.0f, DWRITE_FONT_WEIGHT_REGULAR, g.fBody);
    mkF(L"Segoe UI Variable Text", 11.5f, DWRITE_FONT_WEIGHT_REGULAR, g.fSmall);
    mkF(L"Segoe Fluent Icons", 12.0f, DWRITE_FONT_WEIGHT_REGULAR, g.fGlyph);
    if (g.fGlyph) g.fGlyph->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);

    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g.wic))))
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
                    SUCCEEDED(g.wic->CreateStream(&stream)) &&
                    SUCCEEDED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<void*>(data)), sz)) &&
                    SUCCEEDED(g.wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &dec)) &&
                    SUCCEEDED(dec->GetFrame(0, &frame)) &&
                    SUCCEEDED(g.wic->CreateFormatConverter(&conv)) &&
                    SUCCEEDED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
                {
                    g.dc->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &g.logoBmp);
                }
            }
        }
    }
    return true;
}

void Resize(UINT physW, UINT physH, float scale)
{
    g.scale = scale;
    if (g.w == physW && g.h == physH && g.swap) return;
    g.w = physW; g.h = physH;
    if (!g.swap)
    {
        DXGI_SWAP_CHAIN_DESC1 sc{};
        sc.Width = physW; sc.Height = physH;
        sc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sc.SampleDesc.Count = 1;
        sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sc.BufferCount = 2;
        sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        sc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        if (SUCCEEDED(g.factory->CreateSwapChainForComposition(g.dev.Get(), &sc, nullptr, &g.swap)))
        {
            g.visual->SetContent(g.swap.Get());
            g.dcomp->Commit();
        }
    }
    else
    {
        g.dc->SetTarget(nullptr);
        g.swap->ResizeBuffers(2, physW, physH, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
    }
}

void CaptureBackdrop()
{
    RECT wr{};
    GetWindowRect(g.hwnd, &wr);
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
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib && bits)
    {
        HGDIOBJ old = SelectObject(mem, dib);
        if (BitBlt(mem, 0, 0, w, h, scr, cap.left, cap.top, SRCCOPY | CAPTUREBLT))
        {
            if (!g.snapTex || static_cast<UINT>(w) != g.snapW || static_cast<UINT>(h) != g.snapH)
            {
                g.snapSrv.Reset(); g.snapTex.Reset();
                D3D11_TEXTURE2D_DESC td{ static_cast<UINT>(w), static_cast<UINT>(h), 0, 1, DXGI_FORMAT_B8G8R8A8_UNORM,
                    {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, D3D11_RESOURCE_MISC_GENERATE_MIPS };
                if (SUCCEEDED(g.dev->CreateTexture2D(&td, nullptr, &g.snapTex)))
                    g.dev->CreateShaderResourceView(g.snapTex.Get(), nullptr, &g.snapSrv);
                g.snapW = static_cast<UINT>(w); g.snapH = static_cast<UINT>(h);
            }
            if (g.snapTex && g.snapSrv)
            {
                g.ctx->UpdateSubresource(g.snapTex.Get(), 0, nullptr, bits, w * 4, 0);
                g.ctx->GenerateMips(g.snapSrv.Get());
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
            g.snapLuma = cnt > 0 ? static_cast<float>(sum / cnt) : 0.0f;
            g.snapOrigin = { wr.left - cap.left, wr.top - cap.top };
        }
        SelectObject(mem, old);
    }
    if (dib) DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(nullptr, scr);
}

void Render()
{
    if (!g.swap || !g.snapSrv) return;
    ComPtr<ID3D11Texture2D> back;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(g.swap->GetBuffer(0, IID_PPV_ARGS(&back))) ||
        FAILED(g.dev->CreateRenderTargetView(back.Get(), nullptr, &rtv)))
        return;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(g.ctx->Map(g.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        auto* cb = static_cast<SetupCB*>(mapped.pData);
        const float s = g.scale;
        cb->panel[0] = kPad * s; cb->panel[1] = kPad * s; cb->panel[2] = kPW * s; cb->panel[3] = kPH * s;
        cb->snapSize[0] = static_cast<float>(g.snapW); cb->snapSize[1] = static_cast<float>(g.snapH);
        cb->winSize[0] = static_cast<float>(g.w); cb->winSize[1] = static_cast<float>(g.h);
        cb->misc[0] = kRad * s; cb->misc[1] = 36.0f * s; cb->misc[2] = 22.0f * s; cb->misc[3] = 0.12f;
        cb->snapOrigin[0] = static_cast<float>(g.snapOrigin.x); cb->snapOrigin[1] = static_cast<float>(g.snapOrigin.y);
        cb->pad2[0] = s; cb->pad2[1] = 0.0f;
        g.ctx->Unmap(g.cb.Get(), 0);
    }

    const float clr[4] = { 0, 0, 0, 0 };
    g.ctx->ClearRenderTargetView(rtv.Get(), clr);
    D3D11_VIEWPORT vp{ 0, 0, static_cast<float>(g.w), static_cast<float>(g.h), 0, 1 };
    g.ctx->RSSetViewports(1, &vp);
    g.ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    g.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g.ctx->VSSetShader(g.vs.Get(), nullptr, 0);
    g.ctx->PSSetShader(g.ps.Get(), nullptr, 0);
    g.ctx->PSSetConstantBuffers(0, 1, g.cb.GetAddressOf());
    g.ctx->PSSetShaderResources(0, 1, g.snapSrv.GetAddressOf());
    g.ctx->PSSetSamplers(0, 1, g.sampler.GetAddressOf());
    g.ctx->Draw(3, 0);
    ID3D11ShaderResourceView* nullSrv[1] = { nullptr };
    g.ctx->PSSetShaderResources(0, 1, nullSrv);
    g.ctx->OMSetRenderTargets(0, nullptr, nullptr);

    ComPtr<IDXGISurface> surf;
    ComPtr<ID2D1Bitmap1> target;
    if (SUCCEEDED(back.As(&surf)))
    {
        const float dpi = 96.0f * g.scale;
        const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
        if (SUCCEEDED(g.dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &target)))
        {
            g.dc->SetDpi(dpi, dpi);
            g.dc->SetTarget(target.Get());
            g.dc->BeginDraw();
            g.dc->SetTransform(D2D1::Matrix3x2F::Translation(kPad, kPad));

            const float bright = std::clamp((g.snapLuma - 0.42f) / 0.45f, 0.0f, 1.0f);
            const D2D1_COLOR_F halo = bright > 0.0f ? D2D1::ColorF(0.06f, 0.08f, 0.14f, 0.24f * bright) : D2D1::ColorF(0, 0, 0, 0);
            const D2D1_COLOR_F white = D2D1::ColorF(1, 1, 1, 1);
            const D2D1_COLOR_F muted = D2D1::ColorF(1, 1, 1, 0.85f);
            const D2D1_COLOR_F accent = D2D1::ColorF(0.31f, 0.64f, 1.0f, 1.0f);

            auto fillRR = [&](const R& r, float rad, D2D1_COLOR_F c) {
                g.brush->SetColor(c);
                g.dc->FillRoundedRectangle(D2D1::RoundedRect(Rf(r), rad, rad), g.brush.Get());
            };
            auto strokeRR = [&](const R& r, float rad, D2D1_COLOR_F c, float w = 1.0f) {
                g.brush->SetColor(c);
                g.dc->DrawRoundedRectangle(D2D1::RoundedRect(Rf(r), rad, rad), g.brush.Get(), w);
            };
            auto drawText = [&](const wchar_t* txt, IDWriteTextFormat* f, const R& r, D2D1_COLOR_F c, DWRITE_TEXT_ALIGNMENT al = DWRITE_TEXT_ALIGNMENT_LEADING) {
                if (!f) return;
                f->SetTextAlignment(al);
                const UINT32 len = static_cast<UINT32>(wcslen(txt));
                if (halo.a > 0.0f)
                {
                    g.brush->SetColor(halo);
                    static const float off[4][2] = { {0.8f,0},{-0.8f,0},{0,0.8f},{0,-0.8f} };
                    for (const auto& o : off)
                        g.dc->DrawText(txt, len, f, Rf({ r.x + o[0], r.y + o[1], r.w, r.h }), g.brush.Get());
                }
                g.brush->SetColor(c);
                g.dc->DrawText(txt, len, f, Rf(r), g.brush.Get());
            };

            if (g.logoBmp)
            {
                const D2D1_RECT_F ldst = D2D1::RectF(18, 18, 52, 52);
                g.dc->DrawBitmap(g.logoBmp.Get(), &ldst);
            }
            drawText(L"GlassOS Setup", g.fTitle.Get(), { 58, 16, 220, 28 }, white);
            drawText(L"Liquid Glass Taskbar & Start Menu", g.fSmall.Get(), { 58, 43, 280, 18 }, muted);

            const R cbRect = ItemRect(5);
            fillRR(cbRect, 14.0f, D2D1::ColorF(1, 1, 1, g.hover == 5 ? 0.28f : 0.12f));
            strokeRR(cbRect, 14.0f, D2D1::ColorF(1, 1, 1, 0.35f));
            drawText(L"\uE711", g.fGlyph.Get(), cbRect, white, DWRITE_TEXT_ALIGNMENT_CENTER);

            const R destCard{ 20, 72, 420, 48 };
            fillRR(destCard, 16.0f, D2D1::ColorF(1, 1, 1, 0.08f));
            strokeRR(destCard, 16.0f, D2D1::ColorF(1, 1, 1, 0.22f));
            drawText(L"Install Folder", g.fSmall.Get(), { destCard.x + 14, destCard.y + 6, 200, 16 }, muted);
            drawText(g.installDir.c_str(), g.fSemi.Get(), { destCard.x + 14, destCard.y + 22, destCard.w - 28, 20 }, white);

            const wchar_t* labels[3] = {
                L"Start GlassOS automatically with Windows",
                L"Create Desktop shortcut",
                L"Launch GlassOS after installation"
            };
            const bool vals[3] = { g.optStartup, g.optDesktop, g.optLaunch };
            for (int i = 0; i < 3; ++i)
            {
                const R r = ItemRect(i);
                const bool h = (g.hover == i);
                fillRR(r, 16.0f, D2D1::ColorF(1, 1, 1, h ? 0.20f : 0.10f));
                strokeRR(r, 16.0f, D2D1::ColorF(1, 1, 1, h ? 0.48f : 0.22f));
                drawText(labels[i], g.fSemi.Get(), { r.x + 14, r.y, r.w - 76, r.h }, white);

                const R sw{ r.x + r.w - 56, r.y + 9, 42, 22 };
                fillRR(sw, 11.0f, vals[i] ? accent : D2D1::ColorF(1, 1, 1, 0.20f));
                strokeRR(sw, 11.0f, D2D1::ColorF(1, 1, 1, 0.45f));
                const R knob{ vals[i] ? (sw.x + sw.w - 19) : (sw.x + 3), sw.y + 3, 16, 16 };
                fillRR(knob, 8.0f, white);
            }

            drawText(g.statusText.c_str(), g.fSmall.Get(), { 24, 276, 412, 22 }, muted);

            const R instBtn = ItemRect(3);
            fillRR(instBtn, 18.0f, g.hover == 3 ? D2D1::ColorF(0.41f, 0.72f, 1.0f, 1.0f) : accent);
            strokeRR(instBtn, 18.0f, D2D1::ColorF(1, 1, 1, 0.55f));
            drawText(g.busy ? L"Installing..." : L"Install Now", g.fSemi.Get(), instBtn, white, DWRITE_TEXT_ALIGNMENT_CENTER);

            const R cancelBtn = ItemRect(4);
            fillRR(cancelBtn, 18.0f, D2D1::ColorF(1, 1, 1, g.hover == 4 ? 0.28f : 0.14f));
            strokeRR(cancelBtn, 18.0f, D2D1::ColorF(1, 1, 1, 0.42f));
            drawText(L"Cancel", g.fSemi.Get(), cancelBtn, white, DWRITE_TEXT_ALIGNMENT_CENTER);

            g.dc->EndDraw();
            g.dc->SetTarget(nullptr);
        }
    }
    g.swap->Present(0, 0);
}

void DoInstall()
{
    if (g.busy) return;
    g.busy = true;
    g.statusText = L"Stopping running instances...";
    Render();

    KillProcessByName(L"GlassOS.exe");
    KillProcessByName(L"LiquidBar.exe");
    KillProcessByName(L"LiquidStart.exe");
    Sleep(250);

    g.statusText = L"Installing GlassOS files...";
    Render();

    SHCreateDirectoryExW(nullptr, g.installDir.c_str(), nullptr);

    const std::wstring exePath   = g.installDir + L"\\GlassOS.exe";
    const std::wstring dllPath   = g.installDir + L"\\LiquidBarTAP.dll";
    const std::wstring cfgBar    = g.installDir + L"\\settings.json";
    const std::wstring cfgStart  = g.installDir + L"\\start.json";
    const std::wstring uninstExe = g.installDir + L"\\Uninstall.exe";

    std::wstring errMsg;
    bool ok = ExtractResourceToFile(101, exePath, false, errMsg) &&
              ExtractResourceToFile(102, dllPath, false, errMsg) &&
              ExtractResourceToFile(103, cfgBar, true, errMsg) &&
              ExtractResourceToFile(104, cfgStart, true, errMsg);

    if (!ok)
    {
        g.busy = false;
        g.statusText = L"Installation failed.";
        Render();
        MessageBoxW(g.hwnd, errMsg.c_str(), L"GlassOS Setup", MB_OK | MB_ICONERROR);
        return;
    }

    wchar_t selfPath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, selfPath, MAX_PATH) > 0)
    {
        CopyFileW(selfPath, uninstExe.c_str(), FALSE);
        RegisterUninstaller(g.installDir, uninstExe);
    }

    const std::wstring programs = GetKnownFolder(FOLDERID_Programs);
    if (!programs.empty())
    {
        CreateShortcut(programs + L"\\GlassOS.lnk", exePath, g.installDir, L"GlassOS Liquid Glass Taskbar & Start Menu");
    }
    if (g.optDesktop)
    {
        const std::wstring desktop = GetKnownFolder(FOLDERID_Desktop);
        if (!desktop.empty())
        {
            CreateShortcut(desktop + L"\\GlassOS.lnk", exePath, g.installDir, L"GlassOS Liquid Glass Taskbar & Start Menu");
        }
    }

    SetRegistryStartup(g.optStartup, exePath);

    // Default Windows 11 taskbar Search to Hidden (0) for a clean floating pill
    {
        HKEY sKey = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Search",
                0, nullptr, 0, KEY_WRITE, nullptr, &sKey, nullptr) == ERROR_SUCCESS)
        {
            DWORD mode = 0;
            RegSetValueExW(sKey, L"SearchboxTaskbarMode", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&mode), sizeof(mode));
            RegCloseKey(sKey);
            SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                reinterpret_cast<LPARAM>(L"Software\\Microsoft\\Windows\\CurrentVersion\\Search"));
        }
    }

    if (g.optLaunch)
    {
        ShellExecuteW(nullptr, L"open", exePath.c_str(), nullptr, g.installDir.c_str(), SW_SHOWNORMAL);
    }

    g.busy = false;
    g.statusText = L"Installed successfully!";
    Render();
    MessageBoxW(g.hwnd, L"GlassOS has been installed successfully!", L"GlassOS Setup", MB_OK | MB_ICONINFORMATION);
    DestroyWindow(g.hwnd);
}

int HitTest(float x, float y)
{
    for (int i = 0; i <= 5; ++i)
        if (ItemRect(i).Hit(x, y)) return i;
    return -1;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_MOUSEMOVE:
    {
        if (!g.tracking)
        {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            g.tracking = true;
        }
        const float x = GET_X_LPARAM(lp) / g.scale - kPad;
        const float y = GET_Y_LPARAM(lp) / g.scale - kPad;
        const int h = HitTest(x, y);
        if (h != g.hover) { g.hover = h; Render(); }
        return 0;
    }
    case WM_MOUSELEAVE:
        g.tracking = false;
        if (g.hover != -1) { g.hover = -1; Render(); }
        return 0;

    case WM_LBUTTONDOWN:
    {
        const float x = GET_X_LPARAM(lp) / g.scale - kPad;
        const float y = GET_Y_LPARAM(lp) / g.scale - kPad;
        if (HitTest(x, y) == -1 && y >= 0 && y < 70 && x >= 0 && x < kPW)
        {
            ReleaseCapture();
            SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        }
        return 0;
    }

    case WM_LBUTTONUP:
    {
        if (g.busy) return 0;
        const float x = GET_X_LPARAM(lp) / g.scale - kPad;
        const float y = GET_Y_LPARAM(lp) / g.scale - kPad;
        const int hit = HitTest(x, y);
        switch (hit)
        {
        case 0: g.optStartup = !g.optStartup; break;
        case 1: g.optDesktop = !g.optDesktop; break;
        case 2: g.optLaunch  = !g.optLaunch;  break;
        case 3: DoInstall(); return 0;
        case 4:
        case 5: DestroyWindow(hwnd); return 0;
        default: return 0;
        }
        Render();
        return 0;
    }

    case WM_EXITSIZEMOVE:
        CaptureBackdrop();
        Render();
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(_In_ HINSTANCE hInst, _In_opt_ HINSTANCE, _In_ LPWSTR lpCmdLine, _In_ int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    if (lpCmdLine && wcsstr(lpCmdLine, L"/uninstall") != nullptr)
    {
        const int r = RunUninstall();
        CoUninitialize();
        return r;
    }

    g.installDir = GetKnownFolder(FOLDERID_LocalAppData) + L"\\GlassOS";

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpszClassName = L"GlassOSLiquidSetupWindow";
    RegisterClassExW(&wc);

    g.hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName, L"GlassOS Setup",
        WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, hInst, nullptr);
    if (!g.hwnd) return 1;
    SetWindowDisplayAffinity(g.hwnd, 0x00000011 /* WDA_EXCLUDEFROMCAPTURE */);
    if (!InitGraphics()) return 2;

    HMONITOR mon = MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    g.scale = static_cast<float>(GetDpiForWindow(g.hwnd)) / 96.0f;
    const UINT w = static_cast<UINT>(std::lround(kWinW * g.scale));
    const UINT h = static_cast<UINT>(std::lround(kWinH * g.scale));
    const int x = mi.rcMonitor.left + ((mi.rcMonitor.right - mi.rcMonitor.left) - static_cast<int>(w)) / 2;
    const int y = mi.rcMonitor.top + ((mi.rcMonitor.bottom - mi.rcMonitor.top) - static_cast<int>(h)) / 2;

    SetWindowPos(g.hwnd, HWND_TOP, x, y, static_cast<int>(w), static_cast<int>(h), SWP_NOACTIVATE);
    Resize(w, h, g.scale);
    CaptureBackdrop();
    Render();
    ShowWindow(g.hwnd, SW_SHOW);
    SetForegroundWindow(g.hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return 0;
}
