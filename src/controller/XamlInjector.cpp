#include "XamlInjector.h"

#include <xamlom.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cstdio>

#include "Config.h"

namespace shellix
{

namespace
{

void CtrlLog(const wchar_t* fmt, ...)
{
    wchar_t tempPath[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempPath);
    std::wstring logPath = std::wstring(tempPath) + L"SHELLIX_Controller.log";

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

void AddUniquePid(std::vector<DWORD>& pids, HWND hwnd)
{
    if (!hwnd)
    {
        return;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != 0 && std::find(pids.begin(), pids.end(), pid) == pids.end())
    {
        pids.push_back(pid);
    }
}

BOOL CALLBACK EnumSecondaryTrayProc(HWND hwnd, LPARAM lParam)
{
    wchar_t className[64]{};
    if (GetClassNameW(hwnd, className, ARRAYSIZE(className)) > 0)
    {
        if (wcscmp(className, L"Shell_SecondaryTrayWnd") == 0)
        {
            auto* pids = reinterpret_cast<std::vector<DWORD>*>(lParam);
            AddUniquePid(*pids, hwnd);
        }
    }
    return TRUE;
}

// Processes that host Quick Settings / notification center, depending on Windows build
std::vector<DWORD> FindFlyoutPids()
{
    std::vector<DWORD> pids;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
    {
        return pids;
    }

    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry))
    {
        DWORD entrySession = 0;
        if (_wcsicmp(entry.szExeFile, L"ShellHost.exe") == 0 &&
            ProcessIdToSessionId(entry.th32ProcessID, &entrySession) && entrySession == session)
        {
            CtrlLog(L"FindFlyoutPids: %ls pid=%lu", entry.szExeFile, entry.th32ProcessID);
            pids.push_back(entry.th32ProcessID);
        }
    }
    CloseHandle(snapshot);
    return pids;
}

} // namespace

std::vector<DWORD> XamlInjector::FindTaskbarPids()
{
    std::vector<DWORD> pids;

    // Primary taskbar
    HWND hPrimary = FindWindowW(L"Shell_TrayWnd", nullptr);
    AddUniquePid(pids, hPrimary);

    // Secondary monitor taskbars
    EnumWindows(EnumSecondaryTrayProc, reinterpret_cast<LPARAM>(&pids));

    return pids;
}

bool XamlInjector::InjectIntoTaskbar(const std::wstring& tapDllPath)
{
    const std::vector<DWORD> pids = FindTaskbarPids();
    CtrlLog(L"InjectIntoTaskbar: pids=%zu dll=%ls", pids.size(), tapDllPath.c_str());
    if (pids.empty())
    {
        return false;
    }

    HMODULE hXaml = LoadLibraryW(L"Windows.UI.Xaml.dll");
    if (!hXaml)
    {
        CtrlLog(L"InjectIntoTaskbar: LoadLibraryW(Windows.UI.Xaml.dll) failed err=%lu", GetLastError());
        return false;
    }

    using FnInitXamlDiagEx = HRESULT(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, CLSID, LPCWSTR);
    auto pInitXamlDiagEx = reinterpret_cast<FnInitXamlDiagEx>(
        GetProcAddress(hXaml, "InitializeXamlDiagnosticsEx"));

    if (!pInitXamlDiagEx)
    {
        CtrlLog(L"InjectIntoTaskbar: GetProcAddress(InitializeXamlDiagnosticsEx) failed err=%lu", GetLastError());
        FreeLibrary(hXaml);
        return false;
    }

    bool anySucceeded = false;
    for (DWORD pid : pids)
    {
        for (int attempt = 0; attempt < 5; ++attempt)
        {
            const HRESULT hr = pInitXamlDiagEx(
                L"VisualDiagConnection1",
                pid,
                L"",
                tapDllPath.c_str(),
                CLSID_LiquidBarTAP,
                L"");

            CtrlLog(L"InjectIntoTaskbar: pid=%lu attempt=%d hr=0x%08X", pid, attempt, hr);
            if (SUCCEEDED(hr))
            {
                anySucceeded = true;
                break;
            }
            Sleep(200);
        }
    }

    // Flyout hosts: does not affect the taskbar result
    // Log-only probe of the Quick Settings process
    constexpr bool kProbeFlyouts = true;
    if constexpr (kProbeFlyouts)
    {
        for (DWORD pid : FindFlyoutPids())
        {
            const HRESULT hr = pInitXamlDiagEx(
                L"VisualDiagConnection1", pid, L"", tapDllPath.c_str(), CLSID_LiquidBarTAP, L"");
            CtrlLog(L"InjectIntoFlyout: pid=%lu hr=0x%08X", pid, hr);
        }
    }

    FreeLibrary(hXaml);
    return anySucceeded;
}

} // namespace shellix
