#pragma once

#include <string>
#include "Config.h"

namespace shellix
{

class SettingsLoader
{
public:
    static std::wstring GetExecutableDirectory();
    static std::wstring GetDefaultSettingsPath();
    static LiquidBarSettings LoadFromFile(const std::wstring& filePath);
};

} // namespace shellix
