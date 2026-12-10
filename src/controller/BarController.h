#pragma once

#include <Windows.h>
#include <atomic>
#include <string>
#include <thread>
#include "Config.h"

namespace shellix
{

// Hosts the hidden controller window (for TaskbarCreated broadcasts), injects
// LiquidBarTAP.dll into Explorer/ShellHost, and syncs settings.json via PipeClient.
class BarController
{
public:
    bool Start(HINSTANCE hInstance);
    void Stop();

    void ToggleGlass();
    void ToggleCenterDock();
    void SetAllEnabled(bool on);
    void ReloadSettings();
    const LiquidBarSettings& Settings() const { return m_settings; }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void InjectAndSync();

    HWND m_hwnd = nullptr;
    UINT m_wmTaskbarCreated = 0;
    int m_bootRetries = 0;
    std::atomic<bool> m_stop{ false };
    std::thread m_bootThread;
    LiquidBarSettings m_settings{};
    std::wstring m_settingsPath;
    std::wstring m_tapDllPath;
};

} // namespace shellix
