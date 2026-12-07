#pragma once

#include <Windows.h>
#include <string>
#include <vector>

namespace shellix
{

class XamlInjector
{
public:
    static std::vector<DWORD> FindTaskbarPids();
    static bool InjectIntoTaskbar(const std::wstring& tapDllPath);
};

} // namespace shellix
