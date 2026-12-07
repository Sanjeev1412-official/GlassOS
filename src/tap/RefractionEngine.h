#pragma once

#include <Windows.h>
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include <atomic>
#include <mutex>
#include <thread>

#include <winrt/base.h>
#include <winrt/Windows.UI.Xaml.Controls.h>

namespace shellix
{

struct PillScreenRect
{
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float cornerRadius = 21.0f;
    float dpiScale = 1.0f;
    float tintOpacity = 0.0f;
    bool darkMode = true;
};

// One lens per window that gets glass
enum class LensId
{
    Taskbar,
    Overflow,
    Count
};

class RefractionEngine
{
public:
    RefractionEngine() = default;
    ~RefractionEngine();

    RefractionEngine(const RefractionEngine&) = delete;
    RefractionEngine& operator=(const RefractionEngine&) = delete;

    winrt::Windows::UI::Xaml::Controls::SwapChainPanel GetOrCreatePanel(LensId id);
    // rect.x / rect.y are physical pixels relative to the host window's client area
    void UpdatePillRect(LensId id, const PillScreenRect& rect);
    void Stop();

    static const wchar_t* WindowClass(LensId id);

private:
    static constexpr int kLensCount = static_cast<int>(LensId::Count);

    struct Lens
    {
        winrt::Windows::UI::Xaml::Controls::SwapChainPanel panel{ nullptr };
        PillScreenRect rect{};
        bool dirty = false;
    };

    void RenderThreadProc();

    std::mutex m_mutex;
    Lens m_lenses[kLensCount];

    std::atomic<bool> m_running{ false };
    std::atomic<bool> m_stop{ false };
    HANDLE m_wakeEvent = nullptr;
    std::thread m_thread;
};

} // namespace shellix
