#include "BarController.h"

#include <objbase.h>
#include "PipeClient.h"
#include "SettingsLoader.h"
#include "XamlInjector.h"

namespace shellix
{

namespace
{
constexpr wchar_t kControllerClass[] = L"SHELLIX_Unified_Controller_Window";
} // namespace

bool BarController::Start(HINSTANCE hInstance)
{
    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInstance;
    wc.lpszClassName = kControllerClass;
    RegisterClassExW(&wc);

    m_wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    m_settingsPath     = SettingsLoader::GetDefaultSettingsPath();
    m_tapDllPath       = SettingsLoader::GetExecutableDirectory() + L"\\LiquidBarTAP.dll";
    m_settings         = SettingsLoader::LoadFromFile(m_settingsPath);

    // Top-level hidden window (not HWND_MESSAGE) so it receives TaskbarCreated broadcasts
    m_hwnd = CreateWindowExW(
        0,
        kControllerClass,
        L"GlassOS Controller",
        WS_OVERLAPPED,
        0, 0, 0, 0,
        nullptr,
        nullptr,
        hInstance,
        nullptr);

    if (!m_hwnd)
    {
        return false;
    }

    SetWindowLongPtrW(m_hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    m_stop.store(false);
    m_bootThread = std::thread([this]()
    {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        for (int attempt = 0; attempt < 80 && !m_stop.load(); ++attempt)
        {
            XamlInjector::InjectIntoTaskbar(m_tapDllPath);
            if (PipeClient::SendCommand(IpcCommand::UpdateSettings, m_settings, 2, 40))
            {
                break;
            }
            Sleep(100);
        }
        CoUninitialize();
    });
    return true;
}

void BarController::Stop()
{
    m_stop.store(true);
    if (m_bootThread.joinable())
    {
        m_bootThread.join();
    }
    if (m_hwnd)
    {
        PipeClient::SendCommand(IpcCommand::Restore, m_settings, 3, 100);
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
}

void BarController::ToggleGlass()
{
    m_settings.enabled = !m_settings.enabled;
    PipeClient::SendCommand(IpcCommand::SetEnabled, m_settings);
}

void BarController::ToggleCenterDock()
{
    m_settings.centerDock = !m_settings.centerDock;
    PipeClient::SendCommand(IpcCommand::UpdateSettings, m_settings);
}

void BarController::SetAllEnabled(bool on)
{
    m_settings.enabled = on;
    m_settings.centerDock = on;
    PipeClient::SendCommand(IpcCommand::UpdateSettings, m_settings);
    PipeClient::SendCommand(IpcCommand::SetEnabled, m_settings);
}

void BarController::ReloadSettings()
{
    m_settings = SettingsLoader::LoadFromFile(m_settingsPath);
    PipeClient::SendCommand(IpcCommand::UpdateSettings, m_settings);
}

void BarController::InjectAndSync()
{
    XamlInjector::InjectIntoTaskbar(m_tapDllPath);
    if (PipeClient::SendCommand(IpcCommand::UpdateSettings, m_settings, 2, 50))
    {
        m_bootRetries = 0;
        if (m_hwnd) KillTimer(m_hwnd, 1);
    }
    else if (m_hwnd && m_bootRetries < 40)
    {
        ++m_bootRetries;
        SetTimer(m_hwnd, 1, 250, nullptr);
    }
}

LRESULT CALLBACK BarController::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    auto* self = reinterpret_cast<BarController*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self && self->m_wmTaskbarCreated != 0 && msg == self->m_wmTaskbarCreated)
    {
        self->m_bootRetries = 0;
        self->InjectAndSync();
        return 0;
    }
    if (self && msg == WM_TIMER && wParam == 1)
    {
        KillTimer(hwnd, 1);
        self->InjectAndSync();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace shellix
