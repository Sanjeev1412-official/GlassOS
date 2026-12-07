#include <Windows.h>
#include <shellapi.h>
#include <string>

#include <winrt/base.h>

#include "Config.h"
#include "PipeClient.h"
#include "SettingsLoader.h"
#include "XamlInjector.h"

namespace
{

constexpr UINT WM_TRAYICON       = WM_APP + 1;
constexpr UINT ID_TRAY_ICON      = 1001;
constexpr UINT ID_MENU_TOGGLE      = 2001;
constexpr UINT ID_MENU_CENTER_DOCK = 2002;
constexpr UINT ID_MENU_RELOAD      = 2003;
constexpr UINT ID_MENU_EXIT        = 2004;
constexpr wchar_t kWindowClass[] = L"SHELLIX_Controller_Window";

struct AppState
{
    HWND hwnd = nullptr;
    UINT wmTaskbarCreated = 0;
    NOTIFYICONDATAW nid{};
    shellix::LiquidBarSettings settings{};
    std::wstring settingsPath;
    std::wstring tapDllPath;
};

void ShowTrayMenu(AppState* state)
{
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu)
    {
        return;
    }

    const UINT toggleFlags = MF_STRING | (state->settings.enabled ? MF_CHECKED : MF_UNCHECKED);
    const UINT dockFlags   = MF_STRING | (state->settings.centerDock ? MF_CHECKED : MF_UNCHECKED);
    AppendMenuW(hMenu, toggleFlags, ID_MENU_TOGGLE, L"Toggle Liquid Glass");
    AppendMenuW(hMenu, dockFlags, ID_MENU_CENTER_DOCK, L"Center Dock All");
    AppendMenuW(hMenu, MF_STRING, ID_MENU_RELOAD, L"Reload Settings");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, ID_MENU_EXIT, L"Exit");

    POINT pt{};
    GetCursorPos(&pt);

    SetForegroundWindow(state->hwnd);
    TrackPopupMenu(
        hMenu,
        TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_NONOTIFY,
        pt.x,
        pt.y,
        0,
        state->hwnd,
        nullptr);
    PostMessageW(state->hwnd, WM_NULL, 0, 0);

    DestroyMenu(hMenu);
}

void InjectAndSync(AppState* state)
{
    shellix::XamlInjector::InjectIntoTaskbar(state->tapDllPath);
    shellix::PipeClient::SendCommand(
        shellix::IpcCommand::UpdateSettings,
        state->settings,
        10,
        150);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    auto* state = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    if (state && state->wmTaskbarCreated != 0 && msg == state->wmTaskbarCreated)
    {
        // explorer.exe restarted -> re-add tray icon & re-inject TAP DLL
        Shell_NotifyIconW(NIM_ADD, &state->nid);
        InjectAndSync(state);
        return 0;
    }

    switch (msg)
    {
    case WM_TRAYICON:
        if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU)
        {
            if (state)
            {
                ShowTrayMenu(state);
            }
        }
        else if (LOWORD(lParam) == WM_LBUTTONDBLCLK)
        {
            if (state)
            {
                state->settings.enabled = !state->settings.enabled;
                shellix::PipeClient::SendCommand(
                    shellix::IpcCommand::SetEnabled,
                    state->settings);
            }
        }
        return 0;

    case WM_COMMAND:
        if (state)
        {
            switch (LOWORD(wParam))
            {
            case ID_MENU_TOGGLE:
                state->settings.enabled = !state->settings.enabled;
                shellix::PipeClient::SendCommand(
                    shellix::IpcCommand::SetEnabled,
                    state->settings);
                break;

            case ID_MENU_CENTER_DOCK:
                state->settings.centerDock = !state->settings.centerDock;
                shellix::PipeClient::SendCommand(
                    shellix::IpcCommand::UpdateSettings,
                    state->settings);
                break;

            case ID_MENU_RELOAD:
                state->settings = shellix::SettingsLoader::LoadFromFile(state->settingsPath);
                shellix::PipeClient::SendCommand(
                    shellix::IpcCommand::UpdateSettings,
                    state->settings);
                break;

            case ID_MENU_EXIT:
                shellix::PipeClient::SendCommand(
                    shellix::IpcCommand::Restore,
                    state->settings,
                    3,
                    100);
                DestroyWindow(hwnd);
                break;
            }
        }
        return 0;

    case WM_DESTROY:
        if (state)
        {
            Shell_NotifyIconW(NIM_DELETE, &state->nid);
        }
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(
    _In_ HINSTANCE hInstance,
    _In_opt_ HINSTANCE /*hPrevInstance*/,
    _In_ LPWSTR /*lpCmdLine*/,
    _In_ int /*nCmdShow*/)
{
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    // Ensure single controller instance
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"Local\\SHELLIX_LiquidBar_Singleton");
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        if (hMutex)
        {
            CloseHandle(hMutex);
        }
        return 0;
    }

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInstance;
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);

    AppState state{};
    state.wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    state.settingsPath     = shellix::SettingsLoader::GetDefaultSettingsPath();
    state.tapDllPath       = shellix::SettingsLoader::GetExecutableDirectory() + L"\\LiquidBarTAP.dll";
    state.settings         = shellix::SettingsLoader::LoadFromFile(state.settingsPath);

    // Top-level hidden window (not HWND_MESSAGE) so it receives TaskbarCreated broadcasts
    state.hwnd = CreateWindowExW(
        0,
        kWindowClass,
        L"SHELLIX Controller",
        WS_OVERLAPPED,
        0, 0, 0, 0,
        nullptr,
        nullptr,
        hInstance,
        nullptr);

    if (!state.hwnd)
    {
        if (hMutex)
        {
            CloseHandle(hMutex);
        }
        return 1;
    }

    SetWindowLongPtrW(state.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));

    state.nid.cbSize           = sizeof(NOTIFYICONDATAW);
    state.nid.hWnd             = state.hwnd;
    state.nid.uID              = ID_TRAY_ICON;
    state.nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    state.nid.uCallbackMessage = WM_TRAYICON;
    state.nid.hIcon            = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(state.nid.szTip, L"SHELLIX - Liquid Glass Taskbar");
    Shell_NotifyIconW(NIM_ADD, &state.nid);

    InjectAndSync(&state);

    // Launch companion LiquidStart.exe (liquid-glass Start menu) if present in the same folder
    {
        const std::wstring startExe = shellix::SettingsLoader::GetExecutableDirectory() + L"\\LiquidStart.exe";
        if (GetFileAttributesW(startExe.c_str()) != INVALID_FILE_ATTRIBUTES)
        {
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(startExe.c_str(), nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
            {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
        }
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hMutex)
    {
        CloseHandle(hMutex);
    }
    return static_cast<int>(msg.wParam);
}
