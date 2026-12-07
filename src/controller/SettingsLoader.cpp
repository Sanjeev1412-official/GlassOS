#include "SettingsLoader.h"

#include <Windows.h>
#include <fstream>
#include <sstream>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>

namespace winrt_json = winrt::Windows::Data::Json;

namespace shellix
{

namespace
{

bool TryReadFileUtf8(const std::wstring& path, std::wstring& outContent)
{
    HANDLE hFile = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);

    if (hFile == INVALID_HANDLE_VALUE)
    {
        return false;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart <= 0 || fileSize.QuadPart > 1024 * 1024)
    {
        CloseHandle(hFile);
        return false;
    }

    std::string utf8(static_cast<size_t>(fileSize.QuadPart), '\0');
    DWORD bytesRead = 0;
    const BOOL ok = ReadFile(hFile, utf8.data(), static_cast<DWORD>(utf8.size()), &bytesRead, nullptr);
    CloseHandle(hFile);
    if (!ok || bytesRead == 0)
    {
        return false;
    }

    const int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(bytesRead), nullptr, 0);
    if (wideLen <= 0)
    {
        return false;
    }

    outContent.resize(static_cast<size_t>(wideLen));
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(bytesRead), outContent.data(), wideLen);
    return true;
}

float GetFloatOr(const winrt_json::JsonObject& obj, LPCWSTR key, float fallback)
{
    if (obj.HasKey(key))
    {
        auto val = obj.Lookup(key);
        if (val.ValueType() == winrt_json::JsonValueType::Number)
        {
            return static_cast<float>(val.GetNumber());
        }
    }
    return fallback;
}

bool GetBoolOr(const winrt_json::JsonObject& obj, LPCWSTR key, bool fallback)
{
    if (obj.HasKey(key))
    {
        auto val = obj.Lookup(key);
        if (val.ValueType() == winrt_json::JsonValueType::Boolean)
        {
            return val.GetBoolean();
        }
    }
    return fallback;
}

} // namespace

std::wstring SettingsLoader::GetExecutableDirectory()
{
    wchar_t path[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
    {
        return L".";
    }

    std::wstring fullPath(path, len);
    const size_t slash = fullPath.find_last_of(L"\\/");
    return (slash != std::wstring::npos) ? fullPath.substr(0, slash) : L".";
}

std::wstring SettingsLoader::GetDefaultSettingsPath()
{
    return GetExecutableDirectory() + L"\\settings.json";
}

LiquidBarSettings SettingsLoader::LoadFromFile(const std::wstring& filePath)
{
    LiquidBarSettings settings{};

    std::wstring jsonText;
    if (!TryReadFileUtf8(filePath, jsonText))
    {
        return settings;
    }

    winrt_json::JsonObject root{ nullptr };
    if (!winrt_json::JsonObject::TryParse(jsonText, root) || !root)
    {
        return settings;
    }

    settings.enabled               = GetBoolOr(root, L"enabled", settings.enabled);
    settings.centerDock            = GetBoolOr(root, L"centerDock", settings.centerDock);
    settings.splitPills            = GetBoolOr(root, L"splitPills", settings.splitPills);
    settings.darkMode              = GetBoolOr(root, L"darkMode", settings.darkMode);
    settings.tintOpacity           = GetFloatOr(root, L"tintOpacity", settings.tintOpacity);
    settings.tintLuminosityOpacity = GetFloatOr(root, L"tintLuminosityOpacity", settings.tintLuminosityOpacity);
    settings.cornerRadius          = GetFloatOr(root, L"cornerRadius", settings.cornerRadius);
    settings.dockPaddingX          = GetFloatOr(root, L"dockPaddingX", settings.dockPaddingX);
    settings.pillGap               = GetFloatOr(root, L"pillGap", settings.pillGap);
    settings.borderThickness       = GetFloatOr(root, L"borderThickness", settings.borderThickness);
    settings.rimTopOpacity         = GetFloatOr(root, L"rimTopOpacity", settings.rimTopOpacity);
    settings.rimBottomOpacity      = GetFloatOr(root, L"rimBottomOpacity", settings.rimBottomOpacity);

    if (root.HasKey(L"margin"))
    {
        auto marginVal = root.Lookup(L"margin");
        if (marginVal.ValueType() == winrt_json::JsonValueType::Object)
        {
            auto marginObj = marginVal.GetObject();
            settings.marginLeft   = GetFloatOr(marginObj, L"left", settings.marginLeft);
            settings.marginTop    = GetFloatOr(marginObj, L"top", settings.marginTop);
            settings.marginRight  = GetFloatOr(marginObj, L"right", settings.marginRight);
            settings.marginBottom = GetFloatOr(marginObj, L"bottom", settings.marginBottom);
        }
    }

    return settings;
}

} // namespace shellix
