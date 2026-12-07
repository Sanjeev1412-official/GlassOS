#include "PipeClient.h"

#include <Windows.h>

namespace shellix
{

bool PipeClient::SendCommand(
    IpcCommand command,
    const LiquidBarSettings& settings,
    int maxRetries,
    DWORD retryDelayMs)
{
    IpcMessage msg{};
    msg.magic    = IPC_MAGIC;
    msg.version  = IPC_VERSION;
    msg.command  = command;
    msg.settings = settings;

    for (int attempt = 0; attempt < maxRetries; ++attempt)
    {
        HANDLE hPipe = CreateFileW(
            PIPE_NAME,
            GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            0,
            nullptr);

        if (hPipe == INVALID_HANDLE_VALUE)
        {
            const DWORD err = GetLastError();
            if (err == ERROR_PIPE_BUSY)
            {
                WaitNamedPipeW(PIPE_NAME, retryDelayMs);
            }
            else
            {
                Sleep(retryDelayMs);
            }
            continue;
        }

        DWORD bytesWritten = 0;
        const BOOL ok = WriteFile(hPipe, &msg, sizeof(msg), &bytesWritten, nullptr);
        FlushFileBuffers(hPipe);
        CloseHandle(hPipe);

        if (ok && bytesWritten == sizeof(msg))
        {
            return true;
        }

        Sleep(retryDelayMs);
    }

    return false;
}

} // namespace shellix
