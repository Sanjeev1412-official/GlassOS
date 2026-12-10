// LiquidStart.exe - a replacement Start menu drawn in the same liquid-glass style as the
// LiquidBar taskbar pill. Runs next to LiquidBar.exe and reads the same settings.json.
//
//  * Win key (pressed alone) and a click on the taskbar Start button open this menu instead
//    of the stock one. Win+<key> shortcuts keep working. Tray icon: toggle / exit.
//  * The menu is a topmost, per-pixel-transparent window. Its glass is rendered from a
//    snapshot of the desktop taken right before it opens, so it never captures itself.

#include <Windows.h>
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include <objbase.h>
#include <ole2.h>
#include <initguid.h>
#include <KnownFolders.h>
#include <shlguid.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <commdlg.h>
#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")
#include <wtsapi32.h>
#pragma comment(lib, "wtsapi32.lib")
#include <UIAutomation.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <string>
#include <thread>
#include <vector>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>

#include "Config.h"
#include "SettingsLoader.h"
#include "StartModel.h"
#include "StartRenderer.h"
#ifdef GLASSOS_UNIFIED
#include "BarController.h"
#include "GlassPanel.h"
#endif

using Microsoft::WRL::ComPtr;
using namespace lstart;

namespace
{

constexpr UINT WM_LS_TOGGLE = WM_APP + 1;
constexpr UINT WM_LS_REDRAW = WM_APP + 2;
constexpr UINT WM_LS_TRAY   = WM_APP + 3;
constexpr UINT WM_LS_REHOOK = WM_APP + 4;
constexpr UINT WM_LS_SHOWPANEL = WM_APP + 5;
constexpr UINT TRAY_ID      = 1;
constexpr UINT MENU_TAKEOVER = 3001;
constexpr UINT MENU_OPEN     = 3002;
constexpr UINT MENU_EDIT_CFG = 3003;
constexpr UINT MENU_RELOAD   = 3004;
constexpr UINT MENU_EXIT     = 3005;
#ifdef GLASSOS_UNIFIED
constexpr UINT MENU_BAR_TOGGLE = 3010;
constexpr UINT MENU_BAR_DOCK   = 3011;
constexpr UINT MENU_STARTUP    = 3012;
constexpr UINT MENU_PANEL      = 3013;
#endif
constexpr UINT_PTR TIMER_ANIM  = 1;
constexpr UINT_PTR TIMER_TOAST = 2;
constexpr UINT_PTR TIMER_LIVE  = 3;  // live re-capture of the backdrop so the lens keeps refracting
constexpr ULONG_PTR kInjectMagic = 0x4C535441;  // "LSTA": marks the key we inject ourselves
constexpr wchar_t kClass[] = L"LiquidStartWindow";

struct App
{
    HWND     hwnd = nullptr;
    Renderer r;
    Model    m;
    Ui       ui;
    GlassParams glass;

    bool  visible = false;
    bool  redrawPending = false;
    bool  tracking = false;
    float total = 1.0f;       // physical pixels per DIP (display scale * fit scale)
    POINT snapOrigin{};       // window top-left inside the snapshot
    RECT  capRect{};          // screen region captured for the snapshot (window + margin)
    int   animDir = 0;        // +1 opening, -1 closing
    float animT = 1.0f;       // 0 = droplet at Start icon, 1 = full Start menu
    float dropStartX = kPad + kPanelW * 0.5f;            // Start button centre, window DIPs
    float dropStartY = kPad + kPanelH + 24.0f;
    float blobHalf = 20.0f;                              // half size of the button glass, DIPs
    float animFrom = 0.0f;
    float lastOp = 0.0f;
    bool  animFresh = false;                             // anim clock starts on the first drawn frame
    float footHalf = 22.0f;                              // half width of the neck's foot on the pill, DIPs
    float mPos = 0.0f, mSize = 0.0f, mPh = 0.0f;           // spring outputs (position, size, blob/UI phase)
    float mSide = 0.0f, fromSide = 0.0f;                   // side-edge spring (widening), delayed after lift-off
    float fromPos = 0.0f, fromSize = 0.0f, fromPh = 0.0f;  // values when a close starts
    float pillTopY = kPad + kPanelH + 16.0f;             // top edge of the taskbar pill, window DIPs
    float pillTopOffset = 0.0f;                          // start.json "pillTopOffset": nudge pill top, DIPs (+ = down)
    LARGE_INTEGER animQpcStart{};
    LARGE_INTEGER qpcFreq{};
    ULONGLONG shownAt = 0;
    ULONGLONG appsLoadedAt = 0;
    NOTIFYICONDATAW nid{};
} g;

std::atomic<bool> g_takeover{ true };
std::atomic<bool> g_quit{ false };
std::atomic<LONG> g_sbL{ 0 }, g_sbT{ 0 }, g_sbR{ 0 }, g_sbB{ 0 };
std::atomic<bool> g_sbValid{ false };
std::atomic<uint64_t> g_sbGen{ 0 };
HANDLE g_sbWakeEvent = nullptr;
UINT g_wmTaskbarCreated = 0;
std::atomic<DWORD> g_hookThreadId{ 0 };
DWORD g_stockStartPid = 0;
HWINEVENTHOOK g_winEventShow = nullptr;
HWINEVENTHOOK g_winEventFg = nullptr;
#ifdef GLASSOS_UNIFIED
shellix::BarController g_bar;

bool IsStartupEnabled()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_READ, &key) != ERROR_SUCCESS)
    {
        return false;
    }
    DWORD type = 0, sz = 0;
    const bool exists = (RegQueryValueExW(key, L"GlassOS", nullptr, &type, nullptr, &sz) == ERROR_SUCCESS && sz > 0);
    RegCloseKey(key);
    return exists;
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

void SetStartupEnabled(bool enable)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) == ERROR_SUCCESS)
    {
        if (enable)
        {
            wchar_t exe[MAX_PATH]{};
            const DWORD len = GetModuleFileNameW(nullptr, exe, MAX_PATH);
            if (len > 0 && len < MAX_PATH)
            {
                const std::wstring val = std::wstring(L"\"") + exe + L"\"";
                RegSetValueExW(key, L"GlassOS", 0, REG_SZ, reinterpret_cast<const BYTE*>(val.c_str()),
                    static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
                RunSchtasksSilent(L"/Create /TN \"GlassOS\" /TR \"\\\"" + std::wstring(exe) + L"\\\"\" /SC ONLOGON /RL LIMITED /F");
            }
        }
        else
        {
            RegDeleteValueW(key, L"GlassOS");
            RunSchtasksSilent(L"/Delete /TN \"GlassOS\" /F");
        }
        RegCloseKey(key);
    }
}

void EnsureDefaultStartup()
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\GlassOS", 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &key, nullptr) == ERROR_SUCCESS)
    {
        DWORD val = 0, sz = sizeof(val);
        const bool firstRun = (RegQueryValueExW(key, L"StartupConfigured", nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &sz) != ERROR_SUCCESS);
        if (firstRun)
        {
            SetStartupEnabled(true);
            val = 1;
            RegSetValueExW(key, L"StartupConfigured", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
        }
        else if (IsStartupEnabled())
        {
            DWORD taskReady = 0, tsz = sizeof(taskReady);
            if (RegQueryValueExW(key, L"LogonTaskReady", nullptr, nullptr, reinterpret_cast<LPBYTE>(&taskReady), &tsz) != ERROR_SUCCESS)
            {
                SetStartupEnabled(true);
                taskReady = 1;
                RegSetValueExW(key, L"LogonTaskReady", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&taskReady), sizeof(taskReady));
            }
        }
        RegCloseKey(key);
    }
}

bool IsTaskbarAutoHide()
{
    APPBARDATA abd{ sizeof(abd) };
    return (SHAppBarMessage(ABM_GETSTATE, &abd) & ABS_AUTOHIDE) != 0;
}

GlassPanel g_controlPanel;

void SyncPanelChecks()
{
    g_controlPanel.Refresh();
}

void ShowStart();
void HideStart(bool wakeTaskbar);

void ShowControlPanel()
{
    PanelCallbacks cb;
    cb.getState = []() -> PanelState
    {
        const bool allOn = g_bar.Settings().enabled && g_takeover.load();
        return {
            allOn,
            IsStartupEnabled(),
            IsTaskbarAutoHide(),
            g.glass.accent
        };
    };
    cb.onToggleGlassOS = []()
    {
        const bool next = !(g_bar.Settings().enabled && g_takeover.load());
        g_bar.SetAllEnabled(next);
        g_takeover = next;
        if (!next) HideStart(false);
    };
    cb.onToggleBoot = []() { SetStartupEnabled(!IsStartupEnabled()); };
    cb.onOpenTaskbarSettings = []() { ShellExecuteW(nullptr, L"open", L"ms-settings:taskbar", nullptr, nullptr, SW_SHOWNORMAL); };
    g_controlPanel.Show(GetModuleHandleW(nullptr), cb);
}

bool ConsumeFirstRunTutorialFlag()
{
    bool show = false;
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\GlassOS", 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &key, nullptr) == ERROR_SUCCESS)
    {
        DWORD val = 0, sz = sizeof(val);
        if (RegQueryValueExW(key, L"TutorialShown", nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &sz) != ERROR_SUCCESS || val == 0)
        {
            show = true;
            val = 1;
            RegSetValueExW(key, L"TutorialShown", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
        }
        RegCloseKey(key);
    }
    return show;
}
#endif
bool g_winDown = false, g_winChord = false, g_sbDown = false;
HHOOK g_kbHook = nullptr, g_msHook = nullptr;

void Log(const wchar_t* msg)
{
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring path = std::wstring(tmp) + L"SHELLIX_Start.log";
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"a") == 0 && f)
    {
        fwprintf(f, L"%ls\n", msg);
        fclose(f);
    }
}

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------
bool ReadUtf8(const std::wstring& path, std::wstring& out)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 1024 * 1024)
    {
        CloseHandle(h);
        return false;
    }
    std::string bytes(static_cast<size_t>(sz.QuadPart), '\0');
    DWORD read = 0;
    const BOOL ok = ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(h);
    if (!ok || read == 0)
    {
        return false;
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(read), nullptr, 0);
    if (n <= 0)
    {
        return false;
    }
    out.resize(static_cast<size_t>(n));
    MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(read), out.data(), n);
    return true;
}

bool SystemAppsDark()
{
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light == 0;
}

std::vector<Pinned> DefaultPinned()
{
    return {
        { L"Files",      L"explorer.exe", 0xE838, 0 },
        { L"Edge",       L"msedge",       0xE774, 0 },
        { L"Terminal",   L"wt.exe",       0xE756, 0 },
        { L"Notepad",    L"notepad.exe",  0xE70F, 1 },
        { L"Calculator", L"calc.exe",     0xE8EF, 1 },
        { L"Settings",   L"ms-settings:", 0xE713, 2 },
    };
}

std::vector<Pinned> DefaultSideTools()
{
    return {
        { L"Terminal",     L"wt.exe",                0xE756, 0 },
        { L"Task Manager", L"taskmgr.exe",           0xE9D9, 0 },
        { L"Devices",      L"devmgmt.msc",           0xE7F4, 0 },
        { L"Display",      L"ms-settings:display",   0xE7F8, 0 },
        { L"Bluetooth",    L"ms-settings:bluetooth", 0xE702, 0 },
    };
}

std::vector<Pinned> DefaultBottomBar()
{
    return {
        { L"Explorer",      L"explorer.exe", 0xE8B7, 0 },
        { L"Task Manager",  L"taskmgr.exe",  0xE9D9, 0 },
        { L"Control Panel", L"control.exe",  0xE770, 0 },
    };
}

std::vector<Pinned> DefaultQuickAccess()
{
    return {
        { L"Downloads", L"shell:Downloads",   0xE896, 3 },
        { L"Documents", L"shell:Personal",    0xE8A5, 0 },
        { L"Pictures",  L"shell:My Pictures", 0xE91B, 1 },
        { L"Network",   L"ms-settings:network", 0xE701, 2 },
    };
}

void ParsePinnedArray(const winrt::Windows::Data::Json::JsonObject& obj, LPCWSTR key, std::vector<Pinned>& out, int defaultTint)
{
    if (!obj.HasKey(key)) return;
    std::vector<Pinned> list;
    for (auto const& v : obj.GetNamedArray(key))
    {
        const auto o = v.GetObject();
        Pinned p;
        p.name = std::wstring(o.GetNamedString(L"name", L""));
        p.target = std::wstring(o.GetNamedString(L"target", L""));
        const std::wstring gl = std::wstring(o.GetNamedString(L"glyph", L"E838"));
        p.glyph = static_cast<wchar_t>(std::wcstoul(gl.c_str(), nullptr, 16));
        p.tint = static_cast<int>(o.GetNamedNumber(L"tint", defaultTint));
        if (!p.name.empty() && !p.target.empty())
        {
            list.push_back(std::move(p));
        }
    }
    if (!list.empty())
    {
        out = std::move(list);
    }
}

void LoadConfig()
{
    const std::wstring dir = shellix::SettingsLoader::GetExecutableDirectory();

    // Taskbar settings drive the rim and (by default) light/dark, so both stay in sync
    const shellix::LiquidBarSettings tb = shellix::SettingsLoader::LoadFromFile(dir + L"\\settings.json");
    g.glass.rimTop = tb.rimTopOpacity;
    g.glass.rimBottom = tb.rimBottomOpacity;
    g.glass.frost = 0.04f;  // almost no tint: clear glass (adaptive dim in the shader keeps text readable)
    bool dark = tb.darkMode;
    g.m.pinned      = DefaultPinned();
    g.m.sideTools   = DefaultSideTools();
    g.m.bottomBar   = DefaultBottomBar();
    g.m.quickAccess = DefaultQuickAccess();

    std::wstring text;
    if (ReadUtf8(dir + L"\\start.json", text))
    {
        try
        {
            namespace J = winrt::Windows::Data::Json;
            J::JsonObject obj{ nullptr };
            if (J::JsonObject::TryParse(text, obj))
            {
                if (obj.HasKey(L"frost"))  // optional override; omit to match the taskbar tint
                    g.glass.frost = std::clamp(static_cast<float>(obj.GetNamedNumber(L"frost", 0.0)), 0.0f, 0.9f);

                g.pillTopOffset = static_cast<float>(obj.GetNamedNumber(L"pillTopOffset", 0.0));

                const std::wstring theme = std::wstring(obj.GetNamedString(L"theme", L"dark"));
                if (theme == L"auto")       dark = SystemAppsDark();
                else if (theme == L"taskbar") dark = tb.darkMode;
                else if (theme == L"dark")  dark = true;
                else if (theme == L"light") dark = false;

                if (obj.HasKey(L"accent"))
                {
                    std::wstring hex = std::wstring(obj.GetNamedString(L"accent", L"#4FA3FF"));
                    if (!hex.empty() && hex[0] == L'#') hex.erase(0, 1);
                    if (hex.size() == 6)
                    {
                        const unsigned long rgb = std::wcstoul(hex.c_str(), nullptr, 16);
                        g.glass.accent = D2D1::ColorF(
                            ((rgb >> 16) & 0xFF) / 255.0f,
                            ((rgb >> 8) & 0xFF) / 255.0f,
                            (rgb & 0xFF) / 255.0f,
                            1.0f);
                    }
                }

                ParsePinnedArray(obj, L"pinned",      g.m.pinned,      0);
                ParsePinnedArray(obj, L"sideTools",   g.m.sideTools,   0);
                ParsePinnedArray(obj, L"bottomBar",   g.m.bottomBar,   0);
                ParsePinnedArray(obj, L"quickAccess", g.m.quickAccess, 0);
            }
        }
        catch (...)
        {
            Log(L"start.json: parse failed, using defaults");
        }
    }
    g.glass.dark = dark;
}

// ---------------------------------------------------------------------------
// Data: installed apps (incl. Store apps), recent files, user name
// ---------------------------------------------------------------------------
void EnumApps()
{
    g.m.apps.clear();
    g.r.ClearIcons();

    ComPtr<IShellItem> folder;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&folder))))
    {
        Log(L"EnumApps: AppsFolder unavailable");
        return;
    }
    ComPtr<IEnumShellItems> en;
    if (FAILED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&en))))
    {
        return;
    }

    ComPtr<IShellItem> item;
    ULONG fetched = 0;
    while (en->Next(1, &item, &fetched) == S_OK && fetched == 1)
    {
        PWSTR name = nullptr, parsing = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) &&
            SUCCEEDED(item->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &parsing)) && name && parsing && *name)
        {
            AppEntry a;
            a.name = name;
            a.parsing = parsing;
            a.item = item;
            g.m.apps.push_back(std::move(a));
        }
        CoTaskMemFree(name);
        CoTaskMemFree(parsing);
        item.Reset();
    }

    std::sort(g.m.apps.begin(), g.m.apps.end(), [](const AppEntry& a, const AppEntry& b)
    {
        return CompareStringOrdinal(a.name.c_str(), -1, b.name.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    });
    g.appsLoadedAt = GetTickCount64();
}

void LoadRecent()
{
    g.m.recent.clear();
    PWSTR dir = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Recent, 0, nullptr, &dir)) || !dir)
    {
        return;
    }
    const std::wstring base = dir;
    CoTaskMemFree(dir);

    struct Item { FILETIME t; RecentItem r; };
    std::vector<Item> items;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((base + L"\\*.lnk").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            {
                continue;
            }
            std::wstring name = fd.cFileName;
            if (name.size() > 4)
            {
                name.resize(name.size() - 4);  // drop ".lnk"
            }
            items.push_back({ fd.ftLastWriteTime, { name, base + L"\\" + fd.cFileName } });
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return CompareFileTime(&a.t, &b.t) > 0; });
    for (size_t i = 0; i < items.size() && i < 30; ++i)
    {
        g.m.recent.push_back(items[i].r);
    }
}

void LoadUser()
{
    wchar_t buf[256]{};
    DWORD n = ARRAYSIZE(buf);
    if (GetUserNameW(buf, &n) && buf[0])
    {
        buf[0] = static_cast<wchar_t>(towupper(buf[0]));
        g.m.user = buf;
    }
    else
    {
        g.m.user = L"there";
    }
}

void RebuildRows()
{
    auto lower = [](std::wstring s)
    {
        if (!s.empty())
        {
            CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
        }
        return s;
    };

    g.m.rows.clear();
    switch (g.ui.page)
    {
    case Page::AllApps:
        for (size_t i = 0; i < g.m.apps.size(); ++i)
        {
            g.m.rows.push_back({ g.m.apps[i].name, L"", static_cast<int>(i), L"" });
        }
        break;
    case Page::Search:
    {
        const std::wstring q = lower(g.ui.query);
        std::vector<Row> prefix, contains;
        for (size_t i = 0; i < g.m.apps.size(); ++i)
        {
            const std::wstring n = lower(g.m.apps[i].name);
            const size_t pos = q.empty() ? 0 : n.find(q);
            if (pos == std::wstring::npos)
            {
                continue;
            }
            Row row{ g.m.apps[i].name, L"", static_cast<int>(i), L"" };
            (pos == 0 ? prefix : contains).push_back(std::move(row));
        }
        g.m.rows = std::move(prefix);
        g.m.rows.insert(g.m.rows.end(), contains.begin(), contains.end());
        break;
    }
    default:
        break;
    }
    g.ui.scroll = 0;
    g.ui.selected = 0;
}

void SavePinnedToConfig()
{
    const std::wstring path = shellix::SettingsLoader::GetExecutableDirectory() + L"\\start.json";
    std::wstring text;
    namespace J = winrt::Windows::Data::Json;
    J::JsonObject root;
    if (ReadUtf8(path, text))
    {
        J::JsonObject parsed{ nullptr };
        if (J::JsonObject::TryParse(text, parsed) && parsed)
        {
            root = parsed;
        }
    }
    auto serializeArr = [](const std::vector<Pinned>& items, bool includeTint) {
        J::JsonArray arr;
        for (const Pinned& p : items)
        {
            J::JsonObject item;
            item.SetNamedValue(L"name", J::JsonValue::CreateStringValue(p.name));
            item.SetNamedValue(L"target", J::JsonValue::CreateStringValue(p.target));
            wchar_t gbuf[8]{};
            swprintf_s(gbuf, L"%04X", static_cast<unsigned>(p.glyph));
            item.SetNamedValue(L"glyph", J::JsonValue::CreateStringValue(gbuf));
            if (includeTint)
            {
                item.SetNamedValue(L"tint", J::JsonValue::CreateNumberValue(p.tint));
            }
            arr.Append(item);
        }
        return arr;
    };
    root.SetNamedValue(L"pinned", serializeArr(g.m.pinned, true));
    root.SetNamedValue(L"sideTools", serializeArr(g.m.sideTools, false));

    const winrt::hstring outWide = root.Stringify();
    const int u8Len = WideCharToMultiByte(CP_UTF8, 0, outWide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (u8Len > 1)
    {
        std::string u8(static_cast<size_t>(u8Len - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, outWide.c_str(), -1, u8.data(), u8Len, nullptr, nullptr);
        HANDLE hFile = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile != INVALID_HANDLE_VALUE)
        {
            DWORD written = 0;
            WriteFile(hFile, u8.data(), static_cast<DWORD>(u8.size()), &written, nullptr);
            CloseHandle(hFile);
        }
    }
}

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------
void HideStart(bool wakeTaskbar = false);

void Launch(const std::wstring& target, const wchar_t* params = nullptr, bool asAdmin = false)
{
    ShellExecuteW(nullptr, asAdmin ? L"runas" : L"open", target.c_str(), params, nullptr, SW_SHOWNORMAL);
    HideStart();
}

void LaunchRow(int idx, bool asAdmin = false)
{
    if (idx < 0 || idx >= static_cast<int>(g.m.rows.size()))
    {
        return;
    }
    const Row& row = g.m.rows[idx];
    if (row.appIndex >= 0 && row.appIndex < static_cast<int>(g.m.apps.size()))
    {
        Launch(L"shell:AppsFolder\\" + g.m.apps[row.appIndex].parsing, nullptr, asAdmin);
    }
    else if (!row.path.empty())
    {
        Launch(row.path, nullptr, asAdmin);
    }
}

void PowerAction(int i)
{
    HideStart();
    switch (i)
    {
    case 0: LockWorkStation(); break;
    case 1: ShellExecuteW(nullptr, L"open", L"rundll32.exe", L"powrprof.dll,SetSuspendState 0,1,0", nullptr, SW_HIDE); break;
    case 2: ShellExecuteW(nullptr, L"open", L"shutdown.exe", L"/r /t 0", nullptr, SW_HIDE); break;
    case 3: ShellExecuteW(nullptr, L"open", L"shutdown.exe", L"/s /t 0", nullptr, SW_HIDE); break;
    default: break;
    }
}

// ---------------------------------------------------------------------------
// Drawing / show / hide
// ---------------------------------------------------------------------------
float Sat(float x) { return std::clamp(x, 0.0f, 1.0f); }
float Smooth01(float a, float b, float x) { const float t = Sat((x - a) / (b - a)); return t * t * (3.0f - 2.0f * t); }
float EaseOutCubic(float t) { const float u = 1.0f - t; return 1.0f - u * u * u; }

// Damped spring step response: 0 -> 1 with overshoot. zeta < 1 = bouncy, omega = speed (rad/s).
float Spring(float u, float zeta, float omega)
{
    if (u <= 0.0f) return 0.0f;
    const float wd = omega * std::sqrt(1.0f - zeta * zeta);
    const float e = std::exp(-zeta * omega * u);
    return 1.0f - e * (std::cos(wd * u) + (zeta * omega / wd) * std::sin(wd * u));
}

// Spring value a->b with the overshoot soft-capped (tanh) so a bounce never leaves the window margin
float EdgeCap(float a, float b, float s)
{
    const float v = a + (b - a) * s;
    const float dir = b >= a ? 1.0f : -1.0f;
    const float over = (v - b) * dir;
    if (over <= 0.0f)
    {
        return v;
    }
    constexpr float kCap = kPad - 14.0f;
    return b + dir * kCap * std::tanh(over / kCap);
}

// The slab is a rectangle whose four edges ride springs, starting as a bump on the taskbar pill:
//   sm (main spring)   top edge            -> leads, bouncy
//   sw (side spring)   left / right edges  -> widen only after the drop has lifted off the pill
//   sb (bottom spring) bottom edge         -> lifts off the pill first, drags the neck, then pinches
//   ph                 0..1 linear phase for neck width, blob sink and fades
// The pill itself is never drawn over (masked), so it looks pulled up out of the real pill.
MorphState ComputeMorph(float sm, float sb, float sw, float ph, float& outOffsetY, float& outOpacity)
{
    outOffsetY = 0.0f;
    outOpacity = std::min(1.0f, ph * 14.0f);

    const float L = kPad, T = kPad, R = kPad + kPanelW, B = kPad + kPanelH;
    const float x0 = g.dropStartX;
    const float hw0 = g.footHalf;
    const float top0 = g.pillTopY - 10.0f;   // subtle liquid swell right on the curved pill corner
    const float bot0 = g.pillTopY + 10.0f;   // bottom anchored inside the pill (masked)

    const float left   = EdgeCap(x0 - hw0, L, sw);
    const float right  = EdgeCap(x0 + hw0, R, sw);
    float       top    = EdgeCap(top0, T, sm);
    // Smooth C-infinity surface-tension pull on the bottom edge as the droplet detaches from the pill
    const float lift = 52.0f * std::sin(3.14159265f * ph) * (1.0f - 0.35f * ph);
    const float bottom = EdgeCap(bot0, B, sb) - lift;
    constexpr float kMinH = 34.0f;           // compact droplet height while emerging
    if (bottom - top < kMinH)
    {
        top = bottom - kMinH;
    }
    const float w = right - left;
    const float h = bottom - top;

    MorphState m;
    m.active = true;
    m.x = left;
    m.y = top;
    m.w = w;
    m.h = h;
    m.radius = std::min(std::min(w, h) * 0.5f, kRadius);
    m.uiAlpha = Smooth01(0.52f, 0.96f, std::min(w / kPanelW, h / kPanelH));

    // Blob = meniscus on the taskbar pill's curved corner. Starts slightly flared, thins & sinks smoothly to zero-k pinch-off.
    const float pinch = Smooth01(0.10f, 0.85f, ph);
    m.blobOn = ph < 0.86f;
    m.blobHW = g.footHalf * (1.15f - 0.55f * pinch);
    m.blobHH = 22.0f;
    m.blobX = g.dropStartX + 3.0f * (1.0f - pinch);
    m.blobY = g.pillTopY + m.blobHH + pinch * 48.0f;
    m.blobR = 16.0f;
    m.blobK = 62.0f * (1.0f - pinch);
    m.maskY = g.pillTopY;
    return m;
}

void DoRender()
{
    g.redrawPending = false;
    const int maxScroll = std::max(0, static_cast<int>(g.m.rows.size()) - L::kListRows);
    g.ui.scroll = std::clamp(g.ui.scroll, 0, maxScroll);
    float offY = 0.0f, op = 1.0f;
    const MorphState morph = (g.animT < 0.9999f) ? ComputeMorph(g.mPos, g.mSize, g.mSide, g.mPh, offY, op) : MorphState{};
    g.r.Render(g.ui, g.m, g.glass, g.snapOrigin, morph);
}

void Redraw()
{
    if ((!g.visible && g.animDir == 0) || g.redrawPending)
    {
        return;
    }
    g.redrawPending = true;
    PostMessageW(g.hwnd, WM_LS_REDRAW, 0, 0);
}

bool CaptureMonitor(const RECT& mon)
{
    const int w = mon.right - mon.left;
    const int h = mon.bottom - mon.top;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (dib && bits)
    {
        HGDIOBJ old = SelectObject(mem, dib);
        ok = BitBlt(mem, 0, 0, w, h, screen, mon.left, mon.top, SRCCOPY | CAPTUREBLT) != FALSE;
        if (ok)
        {
            ok = g.r.SetSnapshot(bits, static_cast<UINT>(w), static_cast<UINT>(h));
        }
        SelectObject(mem, old);
    }
    if (dib)
    {
        DeleteObject(dib);
    }
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return ok;
}

void StartAnim(int dir)
{
    g.animDir = dir;
    g.animFrom = g.animT;
    g.fromPos = g.mPos; g.fromSize = g.mSize; g.fromPh = g.mPh; g.fromSide = g.mSide;
    if (g.qpcFreq.QuadPart == 0)
    {
        QueryPerformanceFrequency(&g.qpcFreq);
    }
    QueryPerformanceCounter(&g.animQpcStart);
    g.animFresh = true;  // frames are driven by the message loop (vsync paced), not WM_TIMER
}

bool IsStockStartWindow(HWND hw)
{
    if (!hw) return false;
    wchar_t cls[64]{};
    if (GetClassNameW(hw, cls, ARRAYSIZE(cls)) <= 0 || wcscmp(cls, L"Windows.UI.Core.CoreWindow") != 0)
    {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hw, &pid);
    if (!pid) return false;
    if (g_stockStartPid != 0 && pid == g_stockStartPid)
    {
        return true;
    }
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return false;
    wchar_t exe[MAX_PATH]{};
    DWORD sz = MAX_PATH;
    bool match = false;
    if (QueryFullProcessImageNameW(hProc, 0, exe, &sz))
    {
        CharLowerBuffW(exe, sz);
        if (wcsstr(exe, L"startmenuexperiencehost.exe"))
        {
            g_stockStartPid = pid;
            match = true;
        }
    }
    CloseHandle(hProc);
    return match;
}

void CALLBACK StockStartWinEventProc(HWINEVENTHOOK, DWORD, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD)
{
    if (!g_takeover || !hwnd || idObject != OBJID_WINDOW || idChild != CHILDID_SELF)
    {
        return;
    }
    if (IsStockStartWindow(hwnd))
    {
        PostMessageW(hwnd, WM_ACTIVATE, WA_INACTIVE, 0);
        ShowWindow(hwnd, SW_HIDE);
    }
}

void DismissStockStartMenu()
{
    EnumWindows([](HWND hw, LPARAM) -> BOOL {
        if (!IsWindowVisible(hw)) return TRUE;
        wchar_t cls[64]{};
        if (GetClassNameW(hw, cls, ARRAYSIZE(cls)) > 0 && wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0)
        {
            DWORD pid = 0;
            GetWindowThreadProcessId(hw, &pid);
            if (pid)
            {
                HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
                if (hProc)
                {
                    wchar_t exe[MAX_PATH]{};
                    DWORD sz = MAX_PATH;
                    if (QueryFullProcessImageNameW(hProc, 0, exe, &sz))
                    {
                        CharLowerBuffW(exe, sz);
                        if (wcsstr(exe, L"startmenuexperiencehost.exe"))
                        {
                            PostMessageW(hw, WM_ACTIVATE, WA_INACTIVE, 0);
                            ShowWindow(hw, SW_HIDE);
                        }
                    }
                    CloseHandle(hProc);
                }
            }
        }
        return TRUE;
    }, 0);
}

bool WakeAutoHideTaskbar(HWND tray, const RECT& monRect, float dpiScale, RECT& tr)
{
    if (!tray || !GetWindowRect(tray, &tr))
    {
        return false;
    }
    const LONG hiddenThresh = monRect.bottom - static_cast<LONG>(std::lround(16.0f * dpiScale));
    if (tr.top < hiddenThresh)
    {
        return false;
    }

    // Send Win+T (marked with kInjectMagic so KeyboardHook passes it through) to reveal auto-hidden taskbar
    INPUT in[4]{};
    in[0].type = INPUT_KEYBOARD; in[0].ki.wVk = VK_LWIN; in[0].ki.dwExtraInfo = kInjectMagic;
    in[1].type = INPUT_KEYBOARD; in[1].ki.wVk = 'T';     in[1].ki.dwExtraInfo = kInjectMagic;
    in[2] = in[1]; in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    in[3] = in[0]; in[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, in, sizeof(INPUT));

    const LONG targetTop = monRect.bottom - static_cast<LONG>(std::lround(36.0f * dpiScale));
    const ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < 220)
    {
        Sleep(16);
        if (GetWindowRect(tray, &tr) && tr.top <= targetTop)
        {
            Sleep(24);
            GetWindowRect(tray, &tr);
            break;
        }
    }
    return true;
}

void ShowStart()
{
    if (g.visible || !g_takeover)
    {
        return;
    }

    // Reopened while the close animation is still on screen: hide it first so the desktop
    // snapshot does not contain a ghost of the previous frame
    if (IsWindowVisible(g.hwnd))
    {
        KillTimer(g.hwnd, TIMER_ANIM);
        g.animDir = 0;
        ShowWindow(g.hwnd, SW_HIDE);
        Sleep(40);
    }

    LoadConfig();
    LoadRecent();
    if (g.m.apps.empty())
    {
        EnumApps();
    }

    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    HMONITOR mon = MonitorFromWindow(tray ? tray : GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);

    const float dpiScale = static_cast<float>(tray ? GetDpiForWindow(tray) : 96) / 96.0f;
    LONG anchorBottom = mi.rcWork.bottom;
    RECT tr{};
    const bool woke = WakeAutoHideTaskbar(tray, mi.rcMonitor, dpiScale, tr);
    const LONG hiddenThresh = mi.rcMonitor.bottom - static_cast<LONG>(std::lround(16.0f * dpiScale));
    if (woke || !g_sbValid || g_sbT.load() >= hiddenThresh)
    {
        if (g_sbWakeEvent)
        {
            const uint64_t gen0 = g_sbGen.load();
            SetEvent(g_sbWakeEvent);
            const ULONGLONG t0 = GetTickCount64();
            while (GetTickCount64() - t0 < 120)
            {
                if (g_sbGen.load() != gen0 && g_sbValid && g_sbT.load() < hiddenThresh)
                {
                    break;
                }
                Sleep(5);
            }
        }
    }
    if (tray && GetWindowRect(tray, &tr) &&
        tr.top > (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2 &&
        tr.top < mi.rcMonitor.bottom - static_cast<LONG>(std::lround(12.0f * dpiScale)))
    {
        anchorBottom = std::min(anchorBottom, tr.top);
    }
    if (anchorBottom >= mi.rcMonitor.bottom - static_cast<LONG>(std::lround(12.0f * dpiScale)))
    {
        anchorBottom = mi.rcMonitor.bottom - static_cast<LONG>(std::lround(64.0f * dpiScale));
    }

    const float availH = static_cast<float>(anchorBottom - mi.rcWork.top) / dpiScale - 24.0f;
    const float availW = static_cast<float>(mi.rcMonitor.right - mi.rcMonitor.left) / dpiScale - 16.0f;
    const float fit = std::min({ 1.0f, availH / (kPanelH + kPad), availW / kWinW });
    g.total = dpiScale * fit;

    const UINT w = static_cast<UINT>(std::lround(kWinW * g.total));
    const UINT h = static_cast<UINT>(std::lround((kWinH + kExtra) * g.total));  // extra strip reaches the taskbar button
    const int x = mi.rcMonitor.left + ((mi.rcMonitor.right - mi.rcMonitor.left) - static_cast<int>(w)) / 2;
    const int y = anchorBottom - static_cast<int>(std::lround(16.0f * dpiScale)) +
                  static_cast<int>(std::lround(kPad * g.total)) - static_cast<int>(std::lround(kWinH * g.total));

    // Capture only the window area plus a margin (the lens samples a bit outside the slab)
    const LONG m = 96;
    RECT cap{ std::max<LONG>(mi.rcMonitor.left, x - m), std::max<LONG>(mi.rcMonitor.top, y - m),
              std::min<LONG>(mi.rcMonitor.right, x + static_cast<LONG>(w) + m),
              std::min<LONG>(mi.rcMonitor.bottom, y + static_cast<LONG>(h) + m) };
    if (!CaptureMonitor(cap))
    {
        Log(L"ShowStart: desktop snapshot failed");
        return;
    }
    g.capRect = cap;
    g.snapOrigin = { x - cap.left, y - cap.top };

    g.ui = Ui{};
    g.r.ResetWidgetAnim();
    RebuildRows();

    float btnCx = static_cast<float>(x) + 0.5f * static_cast<float>(w);
    float btnCy = static_cast<float>(y) + (kWinH + 0.5f * kExtra) * g.total;
    float btnSize = 40.0f * g.total;
    const bool sbFresh = g_sbValid && g_sbT.load() < mi.rcMonitor.bottom - static_cast<LONG>(std::lround(16.0f * dpiScale));
    if (sbFresh)
    {
        btnCx = 0.5f * static_cast<float>(g_sbL.load() + g_sbR.load());
        btnCy = 0.5f * static_cast<float>(g_sbT.load() + g_sbB.load());
        btnSize = std::min(static_cast<float>(g_sbR.load() - g_sbL.load() - 8), static_cast<float>(g_sbB.load() - g_sbT.load()));
    }
    else if (g_sbValid)
    {
        btnCx = 0.5f * static_cast<float>(g_sbL.load() + g_sbR.load());
        btnCy = static_cast<float>(tr.top) + 0.5f * static_cast<float>(tr.bottom - tr.top);
    }
    g.blobHalf = std::clamp(btnSize / g.total * 0.5f, 14.0f, 24.0f);
    g.footHalf = std::clamp((g_sbValid ? static_cast<float>(g_sbR.load() - g_sbL.load() - 8) : 40.0f * g.total) / g.total * 0.28f, 8.0f, 13.0f);
    g.dropStartX = std::clamp((btnCx - static_cast<float>(x)) / g.total + 4.0f, g.blobHalf + 4.0f, kWinW - g.blobHalf - 4.0f);
    {
        // Account for the pill's curved left corner (~5 DIPs lower than the flat top)
        const float pillTopScreen = (sbFresh ? static_cast<float>(g_sbT.load()) : static_cast<float>(tr.top) + 4.0f * dpiScale) + (g.pillTopOffset + 5.0f) * g.total;
        g.pillTopY = std::clamp((pillTopScreen - static_cast<float>(y)) / g.total, kPad + kPanelH + 2.0f, kWinH + kExtra - 40.0f);
    }
    g.dropStartY = std::clamp((btnCy - static_cast<float>(y)) / g.total, kPad + kPanelH, kWinH + kExtra - g.blobHalf - 4.0f);
    g.animT = 0.0f;
    g.mPos = g.mSize = g.mPh = g.mSide = 0.0f;

    SetWindowPos(g.hwnd, HWND_TOPMOST, x, y, static_cast<int>(w), static_cast<int>(h), SWP_NOACTIVATE);
    g.r.Resize(w, h, g.total);
    g.r.SetVisual(0.0f, 0.0f);
    g.lastOp = 0.0f;
    g.visible = true;
    g.redrawPending = false;
    DoRender();

    ShowWindow(g.hwnd, SW_SHOW);
    SetForegroundWindow(g.hwnd);
    DismissStockStartMenu();
    g.shownAt = GetTickCount64();
    StartAnim(+1);
    SetTimer(g.hwnd, TIMER_LIVE, 33, nullptr);
}

void HideStart(bool wakeTaskbar)
{
    if (!g.visible)
    {
        return;
    }
    g.visible = false;
    if (wakeTaskbar)
    {
        HWND prevFg = GetForegroundWindow();
        HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
        HMONITOR mon = MonitorFromWindow(tray ? tray : GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(mon, &mi);
        const float dpiScale = static_cast<float>(tray ? GetDpiForWindow(tray) : 96) / 96.0f;
        RECT tr{};
        if (WakeAutoHideTaskbar(tray, mi.rcMonitor, dpiScale, tr))
        {
            CaptureMonitor(g.capRect);
            if (prevFg && prevFg != g.hwnd && prevFg != tray)
            {
                SetForegroundWindow(prevFg);
            }
        }
    }
    StartAnim(-1);
}

void ToggleStart()
{
    if (g.visible)
    {
        HideStart(true);
    }
    else
    {
        ShowStart();
    }
}

// ---------------------------------------------------------------------------
// Hit testing and click handling (panel DIP coordinates)
// ---------------------------------------------------------------------------
Hit HitTest(float x, float y)
{
    if (g.ui.powerOpen)
    {
        for (int i = 0; i < 4; ++i)
        {
            if (L::PowerItem(i).Hit(x, y))
            {
                return { K::PowerItem, i };
            }
        }
        if (L::PowerPopup().Hit(x, y))
        {
            return {};
        }
    }
    for (int i = 0; i < 2; ++i)  if (L::NavRect(i).Hit(x, y))  return { K::Nav, i };
    const int nSide = std::min<int>(5, static_cast<int>(g.m.sideTools.size()));
    for (int i = 0; i < nSide; ++i)
    {
        if (g.ui.customizeMode && L::SideRemove(i).Hit(x, y)) return { K::SideRemove, i };
        if (L::SideTool(i).Hit(x, y)) return { K::SideTool, i };
    }
    if (g.ui.customizeMode && nSide < 5 && L::SideTool(nSide).Hit(x, y)) return { K::AddSideSlot, 0 };
    for (int i = 0; i < 3; ++i)  if (L::RoundBtn(i).Hit(x, y)) return { K::RoundBtn, i };
    if (L::EditBtn().Hit(x, y))   return { K::EditBtn, 0 };
    if (g.ui.customizeMode && g.ui.page != Page::Search && L::BrowseBtn().Hit(x, y)) return { K::BrowseBtn, 0 };
    if (L::Avatar().Hit(x, y))    return { K::Avatar, 0 };

    if (g.ui.page == Page::Pinned)
    {
        const int n = std::min<int>(6, static_cast<int>(g.m.pinned.size()));
        for (int i = 0; i < n; ++i)
        {
            if (g.ui.customizeMode && L::TileRemove(i).Hit(x, y)) return { K::TileRemove, i };
            if (g.ui.customizeMode && i > 0 && L::TileMove(i).Hit(x, y)) return { K::TileMove, i };
            if (L::Tile(i).Hit(x, y))
            {
                return { K::Tile, i };
            }
        }
        if (g.ui.customizeMode && n < 6 && L::Tile(n).Hit(x, y)) return { K::AddPinnedSlot, 0 };
    }
    else
    {
        for (int i = 0; i < L::kListRows; ++i)
        {
            if (g.ui.scroll + i < static_cast<int>(g.m.rows.size()))
            {
                if (g.ui.customizeMode && L::RowPin(i).Hit(x, y))  return { K::RowPin, i };
                if (g.ui.customizeMode && L::RowSide(i).Hit(x, y)) return { K::RowSide, i };
                if (L::ListRow(i).Hit(x, y))
                {
                    return { K::Row, i };
                }
            }
        }
    }

    const int nBar = std::min<int>(3, static_cast<int>(g.m.bottomBar.size()));
    for (int i = 0; i < nBar; ++i)  if (L::BarBtn(i).Hit(x, y))   return { K::BarBtn, i };
    if (L::Cta().Hit(x, y))      return { K::Cta, 0 };
    if (L::RingCard().Hit(x, y)) return { K::BatteryCard, 0 };
    if (L::SysCard().Hit(x, y))  return { K::SysCard, 0 };
    const int nQuick = std::min<int>(4, static_cast<int>(g.m.quickAccess.size()));
    for (int i = 0; i < nQuick; ++i) if (L::QuickTile(i).Hit(x, y)) return { K::QuickTile, i };
    return {};
}

void SetPage(Page p)
{
    g.ui.page = p;
    if (p != Page::Search)
    {
        g.ui.query.clear();
    }
    RebuildRows();
    Redraw();
}

void Activate(Hit h)
{
    switch (h.k)
    {
    case K::Nav:
        if (h.i == 0)      SetPage(Page::Pinned);
        else if (h.i == 1) SetPage(Page::AllApps);
        break;
    case K::SideTool:
        if (h.i >= 0 && h.i < static_cast<int>(g.m.sideTools.size()))
        {
            Launch(g.m.sideTools[h.i].target);
        }
        break;
    case K::Tile:
        if (h.i < static_cast<int>(g.m.pinned.size())) Launch(g.m.pinned[h.i].target);
        break;
    case K::Row:
        LaunchRow(g.ui.scroll + h.i);
        break;
    case K::RoundBtn:
        if (h.i == 0)      PowerAction(0);
        else if (h.i == 1) Launch(L"ms-settings:");
        else               { g.ui.powerOpen = !g.ui.powerOpen; Redraw(); }
        break;
    case K::Cta:
        SetPage(Page::Search);
        break;
    case K::EditBtn:
        g.ui.customizeMode = !g.ui.customizeMode;
        Redraw();
        break;
    case K::TileRemove:
        if (h.i >= 0 && h.i < static_cast<int>(g.m.pinned.size()))
        {
            g.m.pinned.erase(g.m.pinned.begin() + h.i);
            SavePinnedToConfig();
            Redraw();
        }
        break;
    case K::TileMove:
        if (h.i > 0 && h.i < static_cast<int>(g.m.pinned.size()))
        {
            std::swap(g.m.pinned[h.i], g.m.pinned[h.i - 1]);
            SavePinnedToConfig();
            Redraw();
        }
        break;
    case K::SideRemove:
        if (h.i >= 0 && h.i < static_cast<int>(g.m.sideTools.size()))
        {
            g.m.sideTools.erase(g.m.sideTools.begin() + h.i);
            SavePinnedToConfig();
            Redraw();
        }
        break;
    case K::RowPin:
    case K::RowSide:
    {
        const int ridx = g.ui.scroll + h.i;
        if (ridx >= 0 && ridx < static_cast<int>(g.m.rows.size()))
        {
            const Row& rw = g.m.rows[ridx];
            std::wstring tgt = rw.path;
            if (rw.appIndex >= 0 && rw.appIndex < static_cast<int>(g.m.apps.size()))
                tgt = L"shell:AppsFolder\\" + g.m.apps[rw.appIndex].parsing;
            if (!tgt.empty())
            {
                if (h.k == K::RowPin)
                {
                    if (g.m.pinned.size() >= 6) g.m.pinned.pop_back();
                    g.m.pinned.push_back({ rw.title, tgt, 0xE71D, static_cast<int>(g.m.pinned.size() % 4) });
                }
                else
                {
                    if (g.m.sideTools.size() >= 5) g.m.sideTools.pop_back();
                    g.m.sideTools.push_back({ rw.title, tgt, 0xE71D, 0 });
                }
                SavePinnedToConfig();
                g.ui.toastKind = h.k;
                g.ui.toastRow = ridx;
                g.ui.toastUntil = GetTickCount64() + 1000;
                SetTimer(g.hwnd, TIMER_TOAST, 1050, nullptr);
                Redraw();
            }
        }
        break;
    }
    case K::AddPinnedSlot:
    case K::AddSideSlot:
        SetPage(Page::AllApps);
        break;
    case K::BrowseBtn:
    {
        wchar_t fileBuf[MAX_PATH]{};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = g.hwnd;
        ofn.lpstrFilter = L"Apps & Shortcuts (*.exe;*.lnk;*.msc;*.bat)\0*.exe;*.lnk;*.msc;*.bat\0All Files (*.*)\0*.*\0";
        ofn.lpstrFile = fileBuf;
        ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn))
        {
            std::wstring full(fileBuf);
            const size_t sl = full.find_last_of(L"\\/");
            std::wstring nm = (sl != std::wstring::npos) ? full.substr(sl + 1) : full;
            const size_t dot = nm.find_last_of(L'.');
            if (dot != std::wstring::npos) nm = nm.substr(0, dot);
            if (g.m.pinned.size() >= 6) g.m.pinned.pop_back();
            g.m.pinned.push_back({ nm, full, 0xE71D, static_cast<int>(g.m.pinned.size() % 4) });
            SavePinnedToConfig();
            SetPage(Page::Pinned);
        }
        break;
    }
    case K::Avatar:
        Launch(L"ms-settings:yourinfo");
        break;
    case K::PowerItem:
        PowerAction(h.i);
        break;
    case K::BarBtn:
        if (h.i >= 0 && h.i < static_cast<int>(g.m.bottomBar.size()))
        {
            Launch(g.m.bottomBar[h.i].target);
        }
        break;
    case K::BatteryCard:
        Launch(L"ms-settings:batterysaver");
        break;
    case K::SysCard:
        Launch(L"taskmgr.exe");
        break;
    case K::QuickTile:
        if (h.i >= 0 && h.i < static_cast<int>(g.m.quickAccess.size()))
        {
            Launch(g.m.quickAccess[h.i].target);
        }
        break;
    default:
        break;
    }
}

void ToPanel(LPARAM lp, float& x, float& y)
{
    x = static_cast<float>(GET_X_LPARAM(lp)) / g.total - kPad;
    y = static_cast<float>(GET_Y_LPARAM(lp)) / g.total - kPad;
}

void OnChar(wchar_t ch)
{
    if (ch == 27)  // Esc
    {
        if (g.ui.powerOpen)               { g.ui.powerOpen = false; Redraw(); }
        else if (!g.ui.query.empty())     { SetPage(Page::Pinned); }
        else                              { HideStart(); }
        return;
    }
    if (ch == 13)  // Enter (Ctrl+Enter = Run as Admin)
    {
        const bool asAdmin = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (g.ui.page != Page::Pinned && !g.m.rows.empty())
        {
            LaunchRow(std::clamp(g.ui.selected, 0, static_cast<int>(g.m.rows.size()) - 1), asAdmin);
        }
        return;
    }
    if (ch == 8)   // Backspace
    {
        if (!g.ui.query.empty())
        {
            g.ui.query.pop_back();
            if (g.ui.query.empty())
            {
                SetPage(Page::Pinned);
            }
            else
            {
                RebuildRows();
                Redraw();
            }
        }
        return;
    }
    if (ch < 32 || ch == 127)
    {
        return;
    }
    g.ui.query.push_back(ch);
    g.ui.page = Page::Search;
    g.ui.powerOpen = false;
    RebuildRows();
    Redraw();
}

// ---------------------------------------------------------------------------
// Window procedure
// ---------------------------------------------------------------------------
void AnimFrame()
{
    if (g.animDir == 0)
    {
        return;
    }

    // First frame: draw the start pose, wait until it is really on screen, only then start the clock.
    // Window-show hitches then cannot eat the beginning of the animation.
    const bool first = g.animFresh;
    float elapsedMs = 0.0f;
    if (!first && g.qpcFreq.QuadPart > 0)
    {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        elapsedMs = static_cast<float>(now.QuadPart - g.animQpcStart.QuadPart) * 1000.0f / static_cast<float>(g.qpcFreq.QuadPart);
    }
    const float dur = g.animDir > 0 ? 640.0f : 340.0f;
    const float rawT = std::min(1.0f, std::max(0.0f, elapsedMs / dur));

    if (g.animDir > 0)
    {
        const float u = elapsedMs * 0.001f;
        g.mPos  = Spring(u, 0.62f, 17.0f);                            // top edge: bouncy liquid overshoot + smooth settle
        g.mSize = Spring(std::max(0.0f, u - 0.04f), 0.72f, 14.5f);    // bottom edge: lifts off meniscus with gentle bounce
        g.mSide = Spring(std::max(0.0f, u - 0.10f), 0.64f, 16.0f);    // sides: bloom outward with buttery elastic settle
        g.mPh   = Sat(u / 0.30f);
        g.animT = rawT;
    }
    else
    {
        auto smoother = [](float t) {
            t = std::clamp(t, 0.0f, 1.0f);
            return t * t * t * (t * (6.0f * t - 15.0f) + 10.0f);
        };
        const float eSide = smoother(rawT / 0.80f);
        const float eSize = smoother((rawT - 0.06f) / 0.86f);
        const float ePos  = smoother((rawT - 0.12f) / 0.88f);
        const float ePh   = smoother((rawT - 0.05f) / 0.95f);
        g.mSide = g.fromSide * (1.0f - eSide);
        g.mSize = g.fromSize * (1.0f - eSize);
        g.mPos  = g.fromPos  * (1.0f - ePos);
        g.mPh   = g.fromPh   * (1.0f - ePh);
        g.animT = g.animFrom * (1.0f - smoother(rawT));
    }

    float offY = 0.0f, op = 1.0f;
    const MorphState morph = ComputeMorph(g.mPos, g.mSize, g.mSide, g.mPh, offY, op);
    if (std::fabs(op - g.lastOp) > 1e-4f)   // skip the DComp commit when nothing changed
    {
        g.r.SetVisual(offY, op);
        g.lastOp = op;
    }
    g.r.Render(g.ui, g.m, g.glass, g.snapOrigin, morph);
    DwmFlush();  // pace to the compositor: frames land on vsync

    if (first)
    {
        QueryPerformanceCounter(&g.animQpcStart);
        g.animFresh = false;
        return;
    }
    if (rawT >= 1.0f)
    {
        if (g.animDir < 0 && !g.visible)
        {
            ShowWindow(g.hwnd, SW_HIDE);
        }
        g.animDir = 0;
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (g_wmTaskbarCreated != 0 && msg == g_wmTaskbarCreated)
    {
        Shell_NotifyIconW(NIM_DELETE, &g.nid);
        Shell_NotifyIconW(NIM_ADD, &g.nid);
        return 0;
    }

    switch (msg)
    {
    case WM_LS_TOGGLE:
        ToggleStart();
        return 0;

    case WM_LS_SHOWPANEL:
#ifdef GLASSOS_UNIFIED
        ShowControlPanel();
#endif
        return 0;

    case WM_LS_REDRAW:
        if (g.visible || g.animDir != 0)
        {
            DoRender();
        }
        else
        {
            g.redrawPending = false;
        }
        if (g.r.HasPendingIcons())
        {
            Redraw();
        }
        return 0;

    case WM_NCHITTEST:
    {
        // Let clicks fall through the transparent shadow margin to whatever is underneath
        const POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        RECT wr{};
        GetWindowRect(hwnd, &wr);
        const float x = static_cast<float>(pt.x - wr.left) / g.total - kPad;
        const float y = static_cast<float>(pt.y - wr.top) / g.total - kPad;
        return R{ 0, 0, kPanelW, kPanelH }.Hit(x, y) ? HTCLIENT : HTTRANSPARENT;
    }

    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, g.ui.hover.k != K::None ? IDC_HAND : IDC_ARROW));
        return TRUE;

    case WM_MOUSEMOVE:
    {
        if (!g.tracking)
        {
            TRACKMOUSEEVENT t{ sizeof(t), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&t);
            g.tracking = true;
        }
        float x, y;
        ToPanel(lp, x, y);
        const Hit h = HitTest(x, y);
        if (h != g.ui.hover)
        {
            g.ui.hover = h;
            Redraw();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        g.tracking = false;
        g.ui.hover = {};
        Redraw();
        return 0;

    case WM_LBUTTONDOWN:
    {
        float x, y;
        ToPanel(lp, x, y);
        g.ui.down = HitTest(x, y);
        SetCapture(hwnd);
        return 0;
    }

    case WM_LBUTTONUP:
    {
        ReleaseCapture();
        float x, y;
        ToPanel(lp, x, y);
        const Hit h = HitTest(x, y);
        const Hit down = g.ui.down;
        g.ui.down = {};
        if (g.ui.powerOpen && h.k != K::PowerItem && !(h.k == K::RoundBtn && h.i == 2))
        {
            g.ui.powerOpen = false;  // click anywhere else just closes the popup
            Redraw();
            return 0;
        }
        if (h.k != K::None && h == down)
        {
            Activate(h);
        }
        return 0;
    }

    case WM_MOUSEWHEEL:
        if (g.ui.page != Page::Pinned)
        {
            g.ui.scroll -= (GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA) * 2;
            Redraw();
        }
        return 0;

    case WM_KEYDOWN:
        if (wp == VK_F5)
        {
            LoadConfig();
            Redraw();
            return 0;
        }
        if ((wp == VK_UP || wp == VK_DOWN) && g.ui.page != Page::Pinned && !g.m.rows.empty())
        {
            const int maxIdx = static_cast<int>(g.m.rows.size()) - 1;
            g.ui.selected = std::clamp(g.ui.selected + (wp == VK_DOWN ? 1 : -1), 0, maxIdx);
            if (g.ui.selected < g.ui.scroll) g.ui.scroll = g.ui.selected;
            if (g.ui.selected >= g.ui.scroll + L::kListRows) g.ui.scroll = g.ui.selected - L::kListRows + 1;
            Redraw();
            return 0;
        }
        break;

    case WM_RBUTTONUP:
    {
        float x, y;
        ToPanel(lp, x, y);
        const Hit h = HitTest(x, y);
        HMENU menu = CreatePopupMenu();
        if (menu)
        {
            if (h.k == K::Tile && h.i < static_cast<int>(g.m.pinned.size()))
            {
                AppendMenuW(menu, MF_STRING, 4001, L"Open");
                AppendMenuW(menu, MF_STRING, 4002, L"Run as Administrator");
                AppendMenuW(menu, MF_STRING, 4003, L"Unpin from Start");
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            }
            else if (h.k == K::Row && (g.ui.scroll + h.i) < static_cast<int>(g.m.rows.size()))
            {
                AppendMenuW(menu, MF_STRING, 4001, L"Open");
                AppendMenuW(menu, MF_STRING, 4002, L"Run as Administrator");
                AppendMenuW(menu, MF_STRING, 4004, L"Pin to Start");
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            }
            AppendMenuW(menu, MF_STRING, MENU_EDIT_CFG, L"Customize start.json");
            AppendMenuW(menu, MF_STRING, MENU_RELOAD, L"Reload Config (F5)");

            POINT pt{};
            GetCursorPos(&pt);
            const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, hwnd, nullptr);
            DestroyMenu(menu);

            if (cmd == 4001)
            {
                Activate(h);
            }
            else if (cmd == 4002)
            {
                if (h.k == K::Tile && h.i < static_cast<int>(g.m.pinned.size()))
                    Launch(g.m.pinned[h.i].target, nullptr, true);
                else if (h.k == K::Row)
                    LaunchRow(g.ui.scroll + h.i, true);
            }
            else if (cmd == 4003 && h.k == K::Tile && h.i < static_cast<int>(g.m.pinned.size()))
            {
                g.m.pinned.erase(g.m.pinned.begin() + h.i);
                SavePinnedToConfig();
                Redraw();
            }
            else if (cmd == 4004 && h.k == K::Row)
            {
                const int ridx = g.ui.scroll + h.i;
                if (ridx >= 0 && ridx < static_cast<int>(g.m.rows.size()))
                {
                    const Row& rw = g.m.rows[ridx];
                    std::wstring tgt = rw.path;
                    if (rw.appIndex >= 0 && rw.appIndex < static_cast<int>(g.m.apps.size()))
                        tgt = L"shell:AppsFolder\\" + g.m.apps[rw.appIndex].parsing;
                    if (!tgt.empty())
                    {
                        g.m.pinned.push_back({ rw.title, tgt, 0xE71D, static_cast<int>(g.m.pinned.size() % 4) });
                        SavePinnedToConfig();
                        SetPage(Page::Pinned);
                    }
                }
            }
            else if (cmd == MENU_EDIT_CFG)
            {
                Launch(shellix::SettingsLoader::GetExecutableDirectory() + L"\\start.json");
            }
            else if (cmd == MENU_RELOAD)
            {
                LoadConfig();
                Redraw();
            }
        }
        return 0;
    }

    case WM_CHAR:
        OnChar(static_cast<wchar_t>(wp));
        return 0;

    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE && g.visible && GetTickCount64() - g.shownAt > 250)
        {
            HideStart(true);
        }
        return 0;

    case WM_TIMER:
        if (wp == TIMER_ANIM)
        {
            KillTimer(hwnd, TIMER_ANIM);  // legacy: frames now come from the message loop
        }
        else if (wp == TIMER_LIVE)
        {
            if (!g.visible)
            {
                KillTimer(hwnd, TIMER_LIVE);
            }
            else if (g.animDir == 0 && CaptureMonitor(g.capRect))  // our window is excluded from capture, so no feedback
            {
                DoRender();
            }
        }
        else if (wp == TIMER_TOAST)
        {
            KillTimer(hwnd, TIMER_TOAST);
            g.ui.toastKind = K::None;
            g.ui.toastRow = -1;
            Redraw();
        }
        return 0;

    case WM_DISPLAYCHANGE:
        if (g.visible)
        {
            HideStart();
        }
        return 0;

    case WM_LS_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_LBUTTONDBLCLK)
        {
#ifdef GLASSOS_UNIFIED
            ShowControlPanel();
#else
            ShowStart();
#endif
        }
        else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU)
        {
            HMENU menu = CreatePopupMenu();
#ifdef GLASSOS_UNIFIED
            AppendMenuW(menu, MF_STRING, MENU_PANEL, L"Open GlassOS Control Panel");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
#endif
            AppendMenuW(menu, MF_STRING | (g_takeover ? MF_CHECKED : MF_UNCHECKED), MENU_TAKEOVER, L"Use Liquid Start (Win key + Start button)");
            AppendMenuW(menu, MF_STRING, MENU_OPEN, L"Open Start Menu");
#ifdef GLASSOS_UNIFIED
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING | (g_bar.Settings().enabled ? MF_CHECKED : MF_UNCHECKED), MENU_BAR_TOGGLE, L"Taskbar Liquid Glass");
            AppendMenuW(menu, MF_STRING | (g_bar.Settings().centerDock ? MF_CHECKED : MF_UNCHECKED), MENU_BAR_DOCK, L"Center Dock All");
            AppendMenuW(menu, MF_STRING | (IsStartupEnabled() ? MF_CHECKED : MF_UNCHECKED), MENU_STARTUP, L"Start with Windows");
#endif
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, MENU_EDIT_CFG, L"Customize start.json");
            AppendMenuW(menu, MF_STRING, MENU_RELOAD, L"Reload Config");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, MENU_EXIT, L"Exit");
            POINT pt{};
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd);
            TrackPopupMenu(menu, TPM_RIGHTALIGN | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
            PostMessageW(hwnd, WM_NULL, 0, 0);
            DestroyMenu(menu);
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wp))
        {
        case MENU_TAKEOVER:
            g_takeover = !g_takeover;
            if (!g_takeover)
            {
                HideStart();
            }
            break;
        case MENU_OPEN:
            g_takeover = true;
            ShowStart();
            break;
        case MENU_EDIT_CFG:
            ShellExecuteW(nullptr, L"open", (shellix::SettingsLoader::GetExecutableDirectory() + L"\\start.json").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case MENU_RELOAD:
            LoadConfig();
#ifdef GLASSOS_UNIFIED
            g_bar.ReloadSettings();
#endif
            Redraw();
            break;
#ifdef GLASSOS_UNIFIED
        case MENU_BAR_TOGGLE:
            g_bar.ToggleGlass();
            SyncPanelChecks();
            break;
        case MENU_BAR_DOCK:
            g_bar.ToggleCenterDock();
            SyncPanelChecks();
            break;
        case MENU_STARTUP:
            SetStartupEnabled(!IsStartupEnabled());
            SyncPanelChecks();
            break;
        case MENU_PANEL:
            ShowControlPanel();
            break;
#endif
        case MENU_EXIT:
            DestroyWindow(hwnd);
            break;
        }
        return 0;

    case WM_WTSSESSION_CHANGE:
        if (wp == WTS_SESSION_LOCK)
        {
            if (g.visible) HideStart(false);
            g_winDown = false;
            g_winChord = false;
            g_sbDown = false;
        }
        else if (wp == WTS_SESSION_UNLOCK)
        {
            g_winDown = false;
            g_winChord = false;
            g_sbDown = false;
            if (DWORD tid = g_hookThreadId.load()) PostThreadMessageW(tid, WM_LS_REHOOK, 0, 0);
            if (g_sbWakeEvent) SetEvent(g_sbWakeEvent);
            Shell_NotifyIconW(NIM_DELETE, &g.nid);
            Shell_NotifyIconW(NIM_ADD, &g.nid);
#ifdef GLASSOS_UNIFIED
            g_bar.ReloadSettings();
#endif
        }
        return 0;

    case WM_POWERBROADCAST:
        if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND)
        {
            g_winDown = false;
            g_winChord = false;
            g_sbDown = false;
            if (DWORD tid = g_hookThreadId.load()) PostThreadMessageW(tid, WM_LS_REHOOK, 0, 0);
            if (g_sbWakeEvent) SetEvent(g_sbWakeEvent);
            Shell_NotifyIconW(NIM_DELETE, &g.nid);
            Shell_NotifyIconW(NIM_ADD, &g.nid);
#ifdef GLASSOS_UNIFIED
            g_bar.ReloadSettings();
#endif
        }
        return 0;

    case WM_DESTROY:
        WTSUnRegisterSessionNotification(hwnd);
        Shell_NotifyIconW(NIM_DELETE, &g.nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// Taking over Win key and Start button click
// ---------------------------------------------------------------------------
LRESULT CALLBACK KeyboardHook(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && g_takeover)
    {
        const auto* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
        if (k->dwExtraInfo == kInjectMagic)
        {
            return CallNextHookEx(nullptr, code, wp, lp);
        }
        const bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
        const bool up   = wp == WM_KEYUP || wp == WM_SYSKEYUP;
        if (k->vkCode == VK_LWIN || k->vkCode == VK_RWIN)
        {
            if (down)
            {
                if (!g_winDown)
                {
                    g_winDown = true;
                    g_winChord = false;
                }
            }
            else if (up)
            {
                const bool alone = g_winDown && !g_winChord;
                g_winDown = false;
                if (alone)
                {
                    // Send unassigned key 0xE8 + synthetic Win keyup in one atomic batch, and swallow
                    // the real keyup so Windows never sees a lone Win press.
                    INPUT in[3]{};
                    in[0].type = INPUT_KEYBOARD;
                    in[0].ki.wVk = 0xE8;
                    in[0].ki.dwExtraInfo = kInjectMagic;
                    in[1] = in[0];
                    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
                    in[2].type = INPUT_KEYBOARD;
                    in[2].ki.wVk = static_cast<WORD>(k->vkCode);
                    in[2].ki.dwFlags = KEYEVENTF_KEYUP;
                    in[2].ki.dwExtraInfo = kInjectMagic;
                    SendInput(3, in, sizeof(INPUT));
                    PostMessageW(g.hwnd, WM_LS_TOGGLE, 0, 0);
                    return 1;
                }
            }
        }
        else if (down && g_winDown)
        {
            g_winChord = true;  // Win+E, Win+D, ...: leave those alone
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

LRESULT CALLBACK MouseHook(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && g_takeover && g_sbValid)
    {
        const auto* m = reinterpret_cast<const MSLLHOOKSTRUCT*>(lp);
        const RECT rc{ g_sbL, g_sbT, g_sbR, g_sbB };
        const bool inside = PtInRect(&rc, m->pt) != FALSE;
        if (wp == WM_LBUTTONDOWN && inside)
        {
            g_sbDown = true;
            return 1;
        }
        if (wp == WM_LBUTTONUP && g_sbDown)
        {
            g_sbDown = false;
            if (inside)
            {
                PostMessageW(g.hwnd, WM_LS_TOGGLE, 0, 0);
            }
            return 1;
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// Finds the taskbar Start button through UI Automation and keeps its screen rect up to
// date (the dock moves it). The mouse hook only compares against this cached rect.
void StartButtonTracker()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia))))
    {
        Log(L"UIA unavailable: Start button click not captured (Win key still works)");
        CoUninitialize();
        return;
    }

    bool logged = false;
    while (!g_quit)
    {
        bool found = false;
        if (HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr))
        {
            ComPtr<IUIAutomationElement> root;
            ComPtr<IUIAutomationCondition> cond;
            VARIANT v{};
            v.vt = VT_BSTR;
            v.bstrVal = SysAllocString(L"StartButton");
            const HRESULT hrCond = uia->CreatePropertyCondition(UIA_AutomationIdPropertyId, v, &cond);
            VariantClear(&v);
            if (SUCCEEDED(hrCond) && SUCCEEDED(uia->ElementFromHandle(tray, &root)) && root)
            {
                ComPtr<IUIAutomationElement> el;
                if (SUCCEEDED(root->FindFirst(TreeScope_Descendants, cond.Get(), &el)) && el)
                {
                    RECT rc{};
                    if (SUCCEEDED(el->get_CurrentBoundingRectangle(&rc)) && rc.right > rc.left)
                    {
                        g_sbL = rc.left - 4; g_sbT = rc.top; g_sbR = rc.right + 4; g_sbB = rc.bottom;
                        g_sbValid = true;
                        found = true;
                        if (!logged)
                        {
                            wchar_t line[128];
                            swprintf_s(line, L"Start button found: %ld,%ld,%ld,%ld", rc.left, rc.top, rc.right, rc.bottom);
                            Log(line);
                            logged = true;
                        }
                    }
                }
            }
        }
        if (!found)
        {
            g_sbValid = false;
            logged = false;
        }
        g_sbGen.fetch_add(1);
        if (g_sbWakeEvent)
        {
            WaitForSingleObject(g_sbWakeEvent, 300);
        }
        else
        {
            for (int i = 0; i < 3 && !g_quit; ++i)
            {
                Sleep(100);
            }
        }
    }
    CoUninitialize();
}

} // namespace

int WINAPI wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::single_threaded);

#ifdef GLASSOS_UNIFIED
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\SHELLIX_GlassOS_Singleton");
#else
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\SHELLIX_LiquidStart_Singleton");
#endif
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        if (mutex)
        {
            CloseHandle(mutex);
        }
#ifdef GLASSOS_UNIFIED
        if (HWND existing = FindWindowW(kClass, nullptr))
        {
            PostMessageW(existing, WM_LS_SHOWPANEL, 0, 0);
        }
#endif
        return 0;
    }

#ifdef GLASSOS_UNIFIED
    g_bar.Start(hInstance);
    EnsureDefaultStartup();
#endif

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = kClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);

    g.hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClass,
        L"LiquidStart", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, hInstance, nullptr);
    if (!g.hwnd)
    {
        return 1;
    }
    // Keep this window out of screen capture so the live backdrop never contains the menu itself
    SetWindowDisplayAffinity(g.hwnd, 0x00000011 /* WDA_EXCLUDEFROMCAPTURE */);

    if (!g.r.Init(g.hwnd))
    {
        Log(L"Renderer init failed (D3D11 / DirectComposition / shader compile)");
        return 2;
    }

    LoadUser();
    LoadConfig();
    EnumApps();
    LoadRecent();

    // Pre-warm swapchain, D2D/DirectWrite glyph caches, and pinned/app icons while hidden
    {
        HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
        HMONITOR mon = MonitorFromWindow(tray ? tray : GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(mon, &mi);
        const float dpiScale = static_cast<float>(tray ? GetDpiForWindow(tray) : 96) / 96.0f;
        const float availH = static_cast<float>(mi.rcMonitor.bottom - mi.rcMonitor.top) / dpiScale - 88.0f;
        const float availW = static_cast<float>(mi.rcMonitor.right - mi.rcMonitor.left) / dpiScale - 16.0f;
        const float fit = std::min({ 1.0f, availH / (kPanelH + kPad), availW / kWinW });
        g.total = dpiScale * fit;
        const UINT w = static_cast<UINT>(std::lround(kWinW * g.total));
        const UINT h = static_cast<UINT>(std::lround((kWinH + kExtra) * g.total));
        RebuildRows();
        g.r.Resize(w, h, g.total);
        g.r.SetVisual(0.0f, 0.0f);
        uint32_t dummy[4]{};
        g.r.SetSnapshot(dummy, 2, 2);
        g.r.Render(g.ui, g.m, g.glass, { 0, 0 });
    }

    g_wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    WTSRegisterSessionNotification(g.hwnd, NOTIFY_FOR_THIS_SESSION);
    g_winEventShow = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr,
        StockStartWinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    g_winEventFg = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
        StockStartWinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    g.nid.cbSize = sizeof(g.nid);
    g.nid.hWnd = g.hwnd;
    g.nid.uID = TRAY_ID;
    g.nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g.nid.uCallbackMessage = WM_LS_TRAY;
    HICON appIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
    if (!appIcon) appIcon = LoadIconW(nullptr, IDI_APPLICATION);
    g.nid.hIcon = appIcon;
#ifdef GLASSOS_UNIFIED
    wcscpy_s(g.nid.szTip, L"GlassOS - Taskbar & Start");
#else
    wcscpy_s(g.nid.szTip, L"Liquid Start");
#endif
    Shell_NotifyIconW(NIM_ADD, &g.nid);

    std::thread hookThread([&]() {
        g_hookThreadId.store(GetCurrentThreadId());
        HHOOK kb = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHook, hInstance, 0);
        HHOOK ms = SetWindowsHookExW(WH_MOUSE_LL, MouseHook, hInstance, 0);
        MSG hm{};
        while (GetMessageW(&hm, nullptr, 0, 0) > 0)
        {
            if (hm.message == WM_LS_REHOOK)
            {
                if (kb) UnhookWindowsHookEx(kb);
                if (ms) UnhookWindowsHookEx(ms);
                kb = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHook, hInstance, 0);
                ms = SetWindowsHookExW(WH_MOUSE_LL, MouseHook, hInstance, 0);
                continue;
            }
            TranslateMessage(&hm);
            DispatchMessageW(&hm);
        }
        if (kb) UnhookWindowsHookEx(kb);
        if (ms) UnhookWindowsHookEx(ms);
    });
    g_sbWakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::thread tracker(StartButtonTracker);

#ifdef GLASSOS_UNIFIED
    if (ConsumeFirstRunTutorialFlag())
    {
        ShowControlPanel();
    }
#endif

    // Message loop doubles as the animation clock: while animating, draw a frame whenever no
    // message is waiting (each frame blocks on DwmFlush -> locked to vsync, input stays responsive)
    MSG msg{};
    for (;;)
    {
        if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT)
            {
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        else if (g.animDir != 0)
        {
            AnimFrame();
        }
        else if (g.visible && g.r.IsUiAnimating())
        {
            DoRender();
            DwmFlush();
        }
        else
        {
            WaitMessage();
        }
    }

    g_quit = true;
    if (g_winEventShow) UnhookWinEvent(g_winEventShow);
    if (g_winEventFg) UnhookWinEvent(g_winEventFg);
    if (g_sbWakeEvent) SetEvent(g_sbWakeEvent);
    if (DWORD tid = g_hookThreadId.load()) PostThreadMessageW(tid, WM_QUIT, 0, 0);
    if (hookThread.joinable()) hookThread.join();
    tracker.join();
    if (g_sbWakeEvent) CloseHandle(g_sbWakeEvent);
#ifdef GLASSOS_UNIFIED
    g_controlPanel.Destroy();
    g_bar.Stop();
#endif
    if (mutex)
    {
        CloseHandle(mutex);
    }
    return static_cast<int>(msg.wParam);
}