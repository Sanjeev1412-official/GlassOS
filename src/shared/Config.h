#pragma once

#include <Windows.h>
#include <cstdint>

namespace shellix
{

// Custom COM CLSID for LiquidBarTAP: {7E4B9B3A-5D21-4E9C-A1B8-3F4C8E2D1A90}
inline constexpr GUID CLSID_LiquidBarTAP = {
    0x7e4b9b3a, 0x5d21, 0x4e9c, { 0xa1, 0xb8, 0x3f, 0x4c, 0x8e, 0x2d, 0x1a, 0x90 }
};

inline constexpr wchar_t CLSID_LiquidBarTAP_STR[] = L"{7E4B9B3A-5D21-4E9C-A1B8-3F4C8E2D1A90}";
inline constexpr wchar_t PIPE_NAME[] = L"\\\\.\\pipe\\LiquidBarIPC";
inline constexpr uint32_t IPC_MAGIC = 0x53484C58; // "SHLX"
inline constexpr uint32_t IPC_VERSION = 1;

enum class IpcCommand : uint32_t
{
    UpdateSettings = 1,
    SetEnabled     = 2,
    Restore        = 3,
    Ping           = 4
};

struct LiquidBarSettings
{
    bool  enabled               = true;
    bool  centerDock            = true;
    bool  splitPills            = false;
    bool  darkMode              = false;
    float tintOpacity           = 0.06f;
    float tintLuminosityOpacity = 0.04f;
    float cornerRadius          = 21.0f;
    float marginLeft            = 16.0f;
    float marginTop             = 2.0f;
    float marginRight           = 16.0f;
    float marginBottom          = 4.0f;
    float dockPaddingX          = 12.0f;
    float pillGap               = 12.0f;
    float borderThickness       = 1.0f;
    float rimTopOpacity         = 0.58f;
    float rimBottomOpacity      = 0.45f;
};

struct IpcMessage
{
    uint32_t          magic    = IPC_MAGIC;
    uint32_t          version  = IPC_VERSION;
    IpcCommand        command  = IpcCommand::UpdateSettings;
    LiquidBarSettings settings = {};
};

} // namespace shellix
