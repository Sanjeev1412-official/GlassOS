#pragma once

#include "Config.h"

namespace shellix
{

class PipeClient
{
public:
    static bool SendCommand(
        IpcCommand command,
        const LiquidBarSettings& settings,
        int maxRetries = 5,
        DWORD retryDelayMs = 150);
};

} // namespace shellix
