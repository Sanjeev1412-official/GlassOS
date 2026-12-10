#include "VisualTreeStyler.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Xaml.Input.h>

namespace winrt_xaml = winrt::Windows::UI::Xaml;
namespace winrt_ctrl = winrt::Windows::UI::Xaml::Controls;
namespace winrt_media = winrt::Windows::UI::Xaml::Media;
namespace winrt_comp = winrt::Windows::UI::Composition;
namespace winrt_host = winrt::Windows::UI::Xaml::Hosting;

namespace shellix
{

namespace
{

uint8_t ToByteAlpha(float opacity)
{
    const float clamped = std::clamp(opacity, 0.0f, 1.0f);
    return static_cast<uint8_t>(std::lround(clamped * 255.0f));
}

bool ContainsCaseInsensitive(std::wstring_view haystack, std::wstring_view needle)
{
    auto it = std::search(
        haystack.begin(), haystack.end(),
        needle.begin(), needle.end(),
        [](wchar_t a, wchar_t b) { return towlower(a) == towlower(b); });
    return it != haystack.end();
}

void StylerLog(const wchar_t* fmt, ...)
{
    wchar_t tempPath[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempPath);
    std::wstring logPath = std::wstring(tempPath) + L"SHELLIX_TAP.log";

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

void DumpVisualTree(const winrt_xaml::DependencyObject& root, int depth, int maxDepth, FILE* f)
{
    if (!root || depth > maxDepth || !f)
    {
        return;
    }

    std::wstring indent(static_cast<size_t>(depth * 2), L' ');
    std::wstring className = std::wstring(winrt::get_class_name(root));
    std::wstring name;
    double w = 0.0, h = 0.0;
    if (auto fe = root.try_as<winrt_xaml::FrameworkElement>())
    {
        name = std::wstring(fe.Name());
        w = fe.ActualWidth();
        h = fe.ActualHeight();
    }

    fwprintf(f, L"%ls[%d] class=%ls name=%ls (%.0fx%.0f)\n",
        indent.c_str(), depth, className.c_str(), name.empty() ? L"(none)" : name.c_str(), w, h);

    const int32_t childCount = winrt_media::VisualTreeHelper::GetChildrenCount(root);
    for (int32_t i = 0; i < childCount; ++i)
    {
        if (auto child = winrt_media::VisualTreeHelper::GetChild(root, i))
        {
            DumpVisualTree(child, depth + 1, maxDepth, f);
        }
    }
}

} // namespace

namespace
{

// Quick Settings & Language Switcher placement.
std::atomic<long> g_quickAnchorX{ LONG_MIN }; // screen x of the network/volume/battery button
std::atomic<long> g_langAnchorX{ LONG_MIN };  // screen x of the language/input indicator button
HWINEVENTHOOK g_quickHooks[4]{};

bool IsProcessName(HWND hwnd, const wchar_t* targetExe)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    wchar_t exe[MAX_PATH]{};
    DWORD sz = MAX_PATH;
    bool ok = false;
    if (QueryFullProcessImageNameW(h, 0, exe, &sz))
    {
        const wchar_t* base = wcsrchr(exe, L'\\');
        ok = (_wcsicmp(base ? base + 1 : exe, targetExe) == 0);
    }
    CloseHandle(h);
    return ok;
}

void CALLBACK PlaceQuickSettings(HWINEVENTHOOK, DWORD, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD)
{
    if (!hwnd || idObject != OBJID_WINDOW || idChild != CHILDID_SELF)
    {
        return;
    }
    wchar_t cls[64]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    const bool isControlCenter = (wcscmp(cls, L"ControlCenterWindow") == 0);
    bool isLangPopup = (wcscmp(cls, L"InputSwitcherWindow") == 0 ||
                        wcsstr(cls, L"Input") != nullptr ||
                        wcsstr(cls, L"Keyboard") != nullptr);
    const bool isCoreOrPopup = (!isControlCenter && !isLangPopup &&
        (wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0 ||
         wcscmp(cls, L"Xaml_WindowedPopupClass") == 0 ||
         wcsstr(cls, L"Flyout") != nullptr));

    if (!isControlCenter && !isLangPopup && !isCoreOrPopup)
    {
        return;
    }

    RECT rc{};
    if (!GetWindowRect(hwnd, &rc))
    {
        return;
    }

    MONITORINFO mi{ sizeof(mi) };
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi))
    {
        return;
    }

    const long width = rc.right - rc.left;
    const long height = rc.bottom - rc.top;
    if (isCoreOrPopup)
    {
        // Only reposition small bottom-right tray flyouts (Keyboard layout / Input switcher)
        if (width <= 80 || width >= 560 || height <= 80 || height >= 680 ||
            rc.bottom < mi.rcMonitor.bottom - 260 || rc.right < mi.rcWork.right - 360)
        {
            return;
        }
        const bool allowedProc =
            IsProcessName(hwnd, L"ShellExperienceHost.exe") ||
            IsProcessName(hwnd, L"TextInputHost.exe") ||
            IsProcessName(hwnd, L"ShellHost.exe") ||
            IsProcessName(hwnd, L"ctfmon.exe") ||
            IsProcessName(hwnd, L"explorer.exe");
        if (!allowedProc)
        {
            return;
        }
        isLangPopup = true;
    }

    const long anchor = isLangPopup
        ? (g_langAnchorX.load() != LONG_MIN ? g_langAnchorX.load() : g_quickAnchorX.load())
        : g_quickAnchorX.load();
    if (anchor == LONG_MIN)
    {
        return;
    }

    const long maxLeft = (std::max)(mi.rcWork.left, mi.rcWork.right - width);
    const long left = std::clamp(anchor - width / 2, mi.rcWork.left, maxLeft);
    if (std::abs(rc.left - left) > 1) // also stops our own move from looping
    {
        StylerLog(L"PlaceFlyout: cls=%ls rect=%ld,%ld,%ld,%ld -> left=%ld",
            cls, rc.left, rc.top, rc.right, rc.bottom, left);
        if (!SetWindowPos(hwnd, nullptr, left, rc.top, 0, 0,
                SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS))
        {
            StylerLog(L"QuickSettings: move failed err=%lu", GetLastError());
        }
    }
}

// Must run on a thread with a message loop (the taskbar UI thread)
void HookQuickSettings()
{
    if (g_quickHooks[0])
    {
        return;
    }
    const DWORD events[4] = { EVENT_SYSTEM_FOREGROUND, EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_UNCLOAKED, EVENT_OBJECT_SHOW };
    for (int i = 0; i < 4; ++i)
    {
        g_quickHooks[i] = SetWinEventHook(events[i], events[i], nullptr, PlaceQuickSettings, 0, 0, WINEVENT_OUTOFCONTEXT);
    }
    StylerLog(L"QuickSettings: placement hooks installed");
}

void UnhookQuickSettings()
{
    for (HWINEVENTHOOK& hook : g_quickHooks)
    {
        if (hook)
        {
            UnhookWinEvent(hook);
            hook = nullptr;
        }
    }
    g_quickAnchorX.store(LONG_MIN);
    g_langAnchorX.store(LONG_MIN);
}

winrt_xaml::FrameworkElement FindByName(const winrt_xaml::DependencyObject& node, std::wstring_view name, int depth)
{
    if (!node || depth > 10)
    {
        return nullptr;
    }
    if (auto fe = node.try_as<winrt_xaml::FrameworkElement>(); fe && std::wstring_view(fe.Name()) == name)
    {
        return fe;
    }
    const int32_t count = winrt_media::VisualTreeHelper::GetChildrenCount(node);
    for (int32_t i = 0; i < count; ++i)
    {
        if (auto found = FindByName(winrt_media::VisualTreeHelper::GetChild(node, i), name, depth + 1))
        {
            return found;
        }
    }
    return nullptr;
}

// Records where the icons are on screen after the tray has been moved into the pill
void UpdateQuickAnchor(const winrt_xaml::FrameworkElement& sysFrame)
{
    auto button = FindByName(sysFrame, L"ControlCenterButton", 0);
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    RECT trayRect{};
    if (!button || !tray || !GetWindowRect(tray, &trayRect))
    {
        return;
    }
    try
    {
        const auto pt = button.TransformToVisual(nullptr).TransformPoint(
            winrt::Windows::Foundation::Point{ static_cast<float>(button.ActualWidth() * 0.5), 0.0f });
        const float scale = static_cast<float>(GetDpiForWindow(tray)) / 96.0f;
        g_quickAnchorX.store(trayRect.left + std::lround(pt.X * scale));

        auto langBtn = FindByName(sysFrame, L"InputIndicator", 0);
        if (!langBtn) langBtn = FindByName(sysFrame, L"InputSwitcherButton", 0);
        if (langBtn)
        {
            const auto lpt = langBtn.TransformToVisual(nullptr).TransformPoint(
                winrt::Windows::Foundation::Point{ static_cast<float>(langBtn.ActualWidth() * 0.5), 0.0f });
            g_langAnchorX.store(trayRect.left + std::lround(lpt.X * scale));
        }
        else
        {
            const auto spt = sysFrame.TransformToVisual(nullptr).TransformPoint(
                winrt::Windows::Foundation::Point{ 24.0f, 0.0f });
            g_langAnchorX.store(trayRect.left + std::lround(spt.X * scale));
        }
        HookQuickSettings();
    }
    catch (...)
    {
    }
}

} // namespace

bool VisualTreeStyler::IsBackgroundElementName(const std::wstring& name)
{
    if (name.empty())
    {
        return false;
    }

    return name == L"BackgroundFill" ||
           name == L"BackgroundStroke" ||
           name == L"BackgroundElement" ||
           name == L"BackgroundBorder" ||
           name == L"HoverBackground" ||
           name == L"ScreenEdgeStroke" ||
           name == L"StrokeElement" ||
           name == L"TopStroke" ||
           name == L"BottomStroke" ||
           name.rfind(L"BackgroundFill", 0) == 0 ||
           name.rfind(L"BackgroundStroke", 0) == 0;
}

bool VisualTreeStyler::IsAppTrayTarget(const std::wstring& name, const std::wstring& className)
{
    return name == L"TaskbarList" ||
           name == L"TaskbarView" ||
           name == L"TaskbarContainer" ||
           className == L"Taskbar.TaskbarView" ||
           className == L"Taskbar.TaskbarList" ||
           ContainsCaseInsensitive(className, L"TaskbarView");
}

bool VisualTreeStyler::IsSystemTrayTarget(const std::wstring& name, const std::wstring& className)
{
    return name == L"SystemTrayFrame" ||
           name == L"NotificationArea" ||
           className == L"SystemTray.SystemTrayFrame" ||
           ContainsCaseInsensitive(className, L"SystemTrayFrame");
}

winrt_xaml::FrameworkElement VisualTreeStyler::FindRenderablePanel(
    const winrt_xaml::DependencyObject& root,
    int maxDepth)
{
    if (!root || maxDepth < 0)
    {
        return nullptr;
    }

    if (auto fe = root.try_as<winrt_xaml::FrameworkElement>())
    {
        if (fe.try_as<winrt_ctrl::Grid>() || fe.try_as<winrt_ctrl::Border>())
        {
            return fe;
        }
    }

    const int32_t childCount = winrt_media::VisualTreeHelper::GetChildrenCount(root);
    for (int32_t i = 0; i < childCount; ++i)
    {
        if (auto child = winrt_media::VisualTreeHelper::GetChild(root, i))
        {
            if (auto found = FindRenderablePanel(child, maxDepth - 1))
            {
                return found;
            }
        }
    }
    return nullptr;
}

winrt_media::Brush VisualTreeStyler::CreateLiquidGlassBrush(const LiquidBarSettings& settings)
{
    // Pure crystal-clear unblurred glass (no AcrylicBrush mud/blur)
    const uint8_t alpha = ToByteAlpha(std::clamp(settings.tintOpacity, 0.0f, 0.35f));
    if (settings.darkMode)
    {
        return winrt_media::SolidColorBrush{ winrt::Windows::UI::Color{ alpha, 20, 24, 32 } };
    }
    return winrt_media::SolidColorBrush{ winrt::Windows::UI::Color{ alpha, 245, 250, 255 } };
}

winrt_media::Brush VisualTreeStyler::CreateSpecularRimBrush(const LiquidBarSettings& settings)
{
    // Razor-thin natural glass rim: bright top-left and bottom-right catchlights
    winrt_media::LinearGradientBrush rimBrush;
    rimBrush.StartPoint(winrt::Windows::Foundation::Point{ 0.0f, 0.0f });
    rimBrush.EndPoint(winrt::Windows::Foundation::Point{ 1.0f, 1.0f });

    const uint8_t topAlpha = ToByteAlpha(settings.rimTopOpacity);
    const uint8_t midAlpha = ToByteAlpha(std::min(settings.rimTopOpacity, settings.rimBottomOpacity) * 0.14f);
    const uint8_t botAlpha = ToByteAlpha(settings.rimBottomOpacity);

    winrt_media::GradientStop stopTop;
    stopTop.Offset(0.0);
    stopTop.Color(winrt::Windows::UI::Color{ topAlpha, 255, 255, 255 });

    winrt_media::GradientStop stopMid;
    stopMid.Offset(0.5);
    stopMid.Color(winrt::Windows::UI::Color{ midAlpha, 255, 255, 255 });

    winrt_media::GradientStop stopBottom;
    stopBottom.Offset(1.0);
    stopBottom.Color(winrt::Windows::UI::Color{ botAlpha, 255, 255, 255 });

    rimBrush.GradientStops().Append(stopTop);
    rimBrush.GradientStops().Append(stopMid);
    rimBrush.GradientStops().Append(stopBottom);

    return rimBrush;
}

void VisualTreeStyler::OnElementAdded(
    IInspectable* inspectable,
    LPCWSTR elementType,
    LPCWSTR elementName,
    const LiquidBarSettings& settings)
{
    if (!inspectable)
    {
        return;
    }

    winrt::Windows::Foundation::IInspectable obj;
    winrt::copy_from_abi(obj, inspectable);

    auto fe = obj.try_as<winrt_xaml::FrameworkElement>();
    if (!fe)
    {
        return;
    }

    const std::wstring typeStr = elementType ? elementType : L"";
    const std::wstring nameStr = elementName ? elementName : std::wstring(fe.Name());
    const std::wstring classStr = std::wstring(winrt::get_class_name(obj));

    if (nameStr == L"OverflowFlyoutBackgroundBorder")
    {
        if (auto border = fe.try_as<winrt_ctrl::Border>())
        {
            StylerLog(L"Overflow: background element found");
            m_lastSettings = settings;
            TrackOverflow(border);
        }
        return;
    }

    const bool isTaskbarFrame =
        typeStr == L"Taskbar.TaskbarFrame" ||
        classStr == L"Taskbar.TaskbarFrame" ||
        nameStr == L"TaskbarFrame" ||
        ContainsCaseInsensitive(classStr, L"TaskbarFrame");

    if (isTaskbarFrame)
    {
        TrackTaskbarFrame(fe, settings);
        return;
    }

    if (ContainsCaseInsensitive(classStr, L"SystemTray") ||
        ContainsCaseInsensitive(nameStr, L"SystemTray"))
    {
        TrackSystemTrayElement(fe, settings);
    }

    if (IsBackgroundElementName(nameStr) ||
        nameStr == L"RootGrid" ||
        nameStr == L"TaskbarFrameRepeater" ||
        nameStr == L"TaskListButton" ||
        IsAppTrayTarget(nameStr, classStr) ||
        IsSystemTrayTarget(nameStr, classStr))
    {
        if (settings.enabled)
        {
            Apply(settings);
        }
    }
}

void VisualTreeStyler::OnElementRemoved(const LiquidBarSettings& settings)
{
    if (settings.enabled)
    {
        UpdateUnifiedLayout(settings);
    }
}

void VisualTreeStyler::TrackTaskbarFrame(
    const winrt_xaml::FrameworkElement& frame,
    const LiquidBarSettings& settings)
{
    PruneExpired();

    for (auto& existing : m_taskbars)
    {
        if (auto strong = existing.frame.get())
        {
            if (strong == frame)
            {
                DiscoverTreeTargets(frame, existing, 0);
                if (settings.enabled)
                {
                    ApplyToTracked(existing, settings);
                }
                return;
            }
        }
    }

    TrackedTaskbar tracked;
    tracked.frame = winrt::make_weak(frame);
    DiscoverTreeTargets(frame, tracked, 0);

    if (settings.enabled)
    {
        ApplyToTracked(tracked, settings);
    }

    m_taskbars.push_back(std::move(tracked));
    if (settings.enabled)
    {
        UpdateUnifiedLayout(settings);
    }
}

void VisualTreeStyler::DiscoverTreeTargets(
    const winrt_xaml::DependencyObject& root,
    TrackedTaskbar& tracked,
    int depth)
{
    if (!root || depth > 24)
    {
        return;
    }

    if (auto fe = root.try_as<winrt_xaml::FrameworkElement>())
    {
        const std::wstring name = std::wstring(fe.Name());
        const std::wstring className = std::wstring(winrt::get_class_name(fe));

        if (!tracked.container.get())
        {
            if (name == L"RootGrid" ||
                (depth > 0 && (fe.try_as<winrt_ctrl::Grid>() || fe.try_as<winrt_ctrl::Border>())))
            {
                tracked.container = winrt::make_weak(fe);
            }
        }

        if (!tracked.repeater.get() && name == L"TaskbarFrameRepeater")
        {
            tracked.repeater = winrt::make_weak(fe);
        }

        if (!tracked.appTrayTarget.get() && IsAppTrayTarget(name, className))
        {
            auto panel = FindRenderablePanel(fe, 3);
            tracked.appTrayTarget = winrt::make_weak(panel ? panel : fe);
            StylerLog(L"Styler: found appTrayTarget name=%ls class=%ls panel=%ls",
                name.c_str(), className.c_str(), panel ? std::wstring(winrt::get_class_name(panel)).c_str() : L"(self)");
        }

        if (!tracked.systemTrayTarget.get() && IsSystemTrayTarget(name, className))
        {
            auto panel = FindRenderablePanel(fe, 3);
            tracked.systemTrayTarget = winrt::make_weak(panel ? panel : fe);
            StylerLog(L"Styler: found systemTrayTarget name=%ls class=%ls panel=%ls",
                name.c_str(), className.c_str(), panel ? std::wstring(winrt::get_class_name(panel)).c_str() : L"(self)");
        }

        if (IsBackgroundElementName(name))
        {
            const bool alreadyTracked = std::any_of(
                tracked.hiddenBackgrounds.begin(),
                tracked.hiddenBackgrounds.end(),
                [&fe](const SavedBackgroundElement& item) {
                    auto strong = item.element.get();
                    return strong && strong == fe;
                });

            if (!alreadyTracked)
            {
                SavedBackgroundElement saved;
                saved.element = winrt::make_weak(fe.as<winrt_xaml::UIElement>());
                saved.originalOpacity = fe.Opacity();
                tracked.hiddenBackgrounds.push_back(std::move(saved));
            }
        }
    }

    const int32_t childCount = winrt_media::VisualTreeHelper::GetChildrenCount(root);
    for (int32_t i = 0; i < childCount; ++i)
    {
        if (auto child = winrt_media::VisualTreeHelper::GetChild(root, i))
        {
            DiscoverTreeTargets(child, tracked, depth + 1);
        }
    }
}

void VisualTreeStyler::CaptureElementStyle(
    const winrt_xaml::FrameworkElement& element,
    SavedElementStyle& outSaved)
{
    if (outSaved.captured || !element)
    {
        return;
    }

    if (auto grid = element.try_as<winrt_ctrl::Grid>())
    {
        outSaved.captured = true;
        outSaved.originalHorizontalAlignment = grid.HorizontalAlignment();
        outSaved.originalWidth = grid.Width();
        outSaved.originalMargin = grid.Margin();
        outSaved.originalPadding = grid.Padding();
        outSaved.originalCornerRadius = grid.CornerRadius();
        outSaved.originalBorderThickness = grid.BorderThickness();
        outSaved.originalBackground = grid.Background();
        outSaved.originalBorderBrush = grid.BorderBrush();
    }
    else if (auto border = element.try_as<winrt_ctrl::Border>())
    {
        outSaved.captured = true;
        outSaved.originalHorizontalAlignment = border.HorizontalAlignment();
        outSaved.originalWidth = border.Width();
        outSaved.originalMargin = border.Margin();
        outSaved.originalPadding = border.Padding();
        outSaved.originalCornerRadius = border.CornerRadius();
        outSaved.originalBorderThickness = border.BorderThickness();
        outSaved.originalBackground = border.Background();
        outSaved.originalBorderBrush = border.BorderBrush();
    }
    else if (auto control = element.try_as<winrt_ctrl::Control>())
    {
        outSaved.captured = true;
        outSaved.originalHorizontalAlignment = control.HorizontalAlignment();
        outSaved.originalWidth = control.Width();
        outSaved.originalMargin = control.Margin();
        outSaved.originalPadding = control.Padding();
        outSaved.originalCornerRadius = control.CornerRadius();
        outSaved.originalBorderThickness = control.BorderThickness();
        outSaved.originalBackground = control.Background();
        outSaved.originalBorderBrush = control.BorderBrush();
    }
}

void VisualTreeStyler::ApplyPillStyle(
    const winrt_xaml::FrameworkElement& element,
    SavedElementStyle& saved,
    const winrt_xaml::Thickness& margin,
    const winrt_xaml::Thickness& padding,
    const winrt_xaml::CornerRadius& radius,
    const winrt_xaml::Thickness& borderThickness,
    const winrt_media::Brush& background,
    const winrt_media::Brush& borderBrush,
    bool autoWidthCenter)
{
    if (!element)
    {
        return;
    }

    CaptureElementStyle(element, saved);

    const auto align = autoWidthCenter
        ? winrt_xaml::HorizontalAlignment::Center
        : saved.originalHorizontalAlignment;
    const double width = autoWidthCenter
        ? std::numeric_limits<double>::quiet_NaN()
        : saved.originalWidth;

    if (auto grid = element.try_as<winrt_ctrl::Grid>())
    {
        grid.HorizontalAlignment(align);
        grid.Width(width);
        grid.Margin(margin);
        grid.Padding(padding);
        grid.CornerRadius(radius);
        grid.BorderThickness(borderThickness);
        grid.Background(background);
        grid.BorderBrush(borderBrush);
    }
    else if (auto border = element.try_as<winrt_ctrl::Border>())
    {
        border.HorizontalAlignment(align);
        border.Width(width);
        border.Margin(margin);
        border.Padding(padding);
        border.CornerRadius(radius);
        border.BorderThickness(borderThickness);
        border.Background(background);
        border.BorderBrush(borderBrush);
    }
    else if (auto control = element.try_as<winrt_ctrl::Control>())
    {
        control.HorizontalAlignment(align);
        control.Width(width);
        control.Margin(margin);
        control.Padding(padding);
        control.CornerRadius(radius);
        control.BorderThickness(borderThickness);
        control.Background(background);
        control.BorderBrush(borderBrush);
    }
}

void VisualTreeStyler::RestoreElementStyle(
    const winrt_xaml::FrameworkElement& element,
    SavedElementStyle& saved)
{
    if (!element || !saved.captured)
    {
        return;
    }

    if (auto grid = element.try_as<winrt_ctrl::Grid>())
    {
        grid.HorizontalAlignment(saved.originalHorizontalAlignment);
        grid.Width(saved.originalWidth);
        grid.Margin(saved.originalMargin);
        grid.Padding(saved.originalPadding);
        grid.CornerRadius(saved.originalCornerRadius);
        grid.BorderThickness(saved.originalBorderThickness);
        grid.Background(saved.originalBackground);
        grid.BorderBrush(saved.originalBorderBrush);
    }
    else if (auto border = element.try_as<winrt_ctrl::Border>())
    {
        border.HorizontalAlignment(saved.originalHorizontalAlignment);
        border.Width(saved.originalWidth);
        border.Margin(saved.originalMargin);
        border.Padding(saved.originalPadding);
        border.CornerRadius(saved.originalCornerRadius);
        border.BorderThickness(saved.originalBorderThickness);
        border.Background(saved.originalBackground);
        border.BorderBrush(saved.originalBorderBrush);
    }
    else if (auto control = element.try_as<winrt_ctrl::Control>())
    {
        control.HorizontalAlignment(saved.originalHorizontalAlignment);
        control.Width(saved.originalWidth);
        control.Margin(saved.originalMargin);
        control.Padding(saved.originalPadding);
        control.CornerRadius(saved.originalCornerRadius);
        control.BorderThickness(saved.originalBorderThickness);
        control.Background(saved.originalBackground);
        control.BorderBrush(saved.originalBorderBrush);
    }

    saved.captured = false;
}

void VisualTreeStyler::Apply(const LiquidBarSettings& settings)
{
    m_lastSettings = settings;
    PruneExpired();
    if (!settings.enabled)
    {
        Restore();
        return;
    }

    for (auto& tracked : m_taskbars)
    {
        if (auto frame = tracked.frame.get())
        {
            DiscoverTreeTargets(frame, tracked, 0);
            ApplyToTracked(tracked, settings);
        }
    }

    for (auto& tray : m_systemTrays)
    {
        ApplyToSystemTray(tray, settings);
    }

    UpdateUnifiedLayout(settings);
    if (auto background = m_overflow.background.get())
    {
        TrackOverflow(background);
    }
}

void VisualTreeStyler::Restore()
{
    PruneExpired();
    for (auto& tracked : m_taskbars)
    {
        RestoreTracked(tracked);
    }
    for (auto& tray : m_systemTrays)
    {
        RestoreSystemTray(tray);
    }
    UnhookAllHoverAnimations();
    UnhookQuickSettings();
    RestoreOverflow();
    m_refractionEngine.Stop();
}

void VisualTreeStyler::UpdateAppPillBounds(TrackedTaskbar& tracked, const LiquidBarSettings& settings)
{
    auto pill = tracked.appPill.get();
    auto repeater = tracked.repeater.get();
    auto frame = tracked.frame.get();
    if (!pill || !repeater || !frame)
    {
        return;
    }

    const int32_t count = winrt_media::VisualTreeHelper::GetChildrenCount(repeater);
    double minX = (std::numeric_limits<double>::max)();
    double maxX = 0.0;
    bool foundAny = false;

    for (int32_t i = 0; i < count; ++i)
    {
        auto childObj = winrt_media::VisualTreeHelper::GetChild(repeater, i);
        auto child = childObj.try_as<winrt_xaml::FrameworkElement>();
        if (!child)
        {
            continue;
        }

        const std::wstring childClass = std::wstring(winrt::get_class_name(child));
        const std::wstring childName = std::wstring(child.Name());
        const bool isDockItem =
            childName == L"LaunchListButton" ||
            childName == L"TaskListButton" ||
            childClass == L"Taskbar.ExperienceToggleButton" ||
            childClass == L"Taskbar.TaskListButton";

        if (!isDockItem)
        {
            continue;
        }

        if (std::abs(tracked.lastAppShiftX) > 0.1)
        {
            child.RenderTransform(nullptr);
        }

        const double w = child.ActualWidth();
        if (w <= 0.0)
        {
            continue;
        }

        try
        {
            auto transform = child.TransformToVisual(frame);
            const auto pt = transform.TransformPoint(winrt::Windows::Foundation::Point{ 0.0f, 0.0f });
            const double rawX = static_cast<double>(pt.X) - tracked.lastAppShiftX;
            minX = (std::min)(minX, rawX);
            maxX = (std::max)(maxX, rawX + w);
            foundAny = true;
        }
        catch (...)
        {
        }
    }
    tracked.lastAppShiftX = 0.0;

    if (!foundAny || maxX <= minX)
    {
        pill.Visibility(winrt_xaml::Visibility::Collapsed);
        return;
    }

    const double padX = static_cast<double>(std::max(0.0f, settings.dockPaddingX));
    const double left = std::max(0.0, minX - padX);
    const double width = (maxX - minX) + (2.0 * padX);

    pill.Visibility(winrt_xaml::Visibility::Visible);
    if (std::abs(left - tracked.lastPillLeft) >= 0.5 || std::abs(width - tracked.lastPillWidth) >= 0.5)
    {
        tracked.lastPillLeft = left;
        tracked.lastPillWidth = width;
        pill.Width(width);
        pill.Margin(winrt_xaml::Thickness{
            left,
            static_cast<double>(settings.marginTop),
            0.0,
            static_cast<double>(settings.marginBottom)
        });
    }
}

void VisualTreeStyler::ApplyToTracked(TrackedTaskbar& tracked, const LiquidBarSettings& settings)
{
    m_lastSettings = settings;
    tracked.lastPillWidth = -1.0; // resend rect so changed tint settings reach the lens

    // 1. Hide stock opaque background & edge strokes
    for (auto& bg : tracked.hiddenBackgrounds)
    {
        if (auto el = bg.element.get())
        {
            el.Opacity(0.0);
        }
    }

    auto container = tracked.container.get();
    if (!container)
    {
        container = tracked.frame.get();
    }
    if (!container)
    {
        return;
    }

    const double r = static_cast<double>(std::max(0.0f, settings.cornerRadius));
    const winrt_xaml::CornerRadius pillRadius{ r, r, r, r };
    const double t = static_cast<double>(std::max(0.0f, settings.borderThickness));
    const winrt_xaml::Thickness pillBorder{ t, t, t, t };

    // Ensure RootGrid stays completely transparent so only our floating pills are visible
    CaptureElementStyle(container, tracked.savedContainer);
    if (auto rootGrid = container.try_as<winrt_ctrl::Grid>())
    {
        rootGrid.Background(nullptr);
        rootGrid.BorderBrush(nullptr);
        rootGrid.BorderThickness(winrt_xaml::Thickness{ 0.0, 0.0, 0.0, 0.0 });
        rootGrid.Margin(winrt_xaml::Thickness{ 0.0, 0.0, 0.0, 0.0 });

        auto pill = tracked.appPill.get();
        if (!pill)
        {
            winrt_ctrl::Border newPill;
            newPill.Name(L"ShellixAppPill");
            newPill.IsHitTestVisible(false);
            newPill.HorizontalAlignment(winrt_xaml::HorizontalAlignment::Left);
            newPill.VerticalAlignment(winrt_xaml::VerticalAlignment::Stretch);

            // Insert right after BackgroundControl (index 1) so it sits behind TaskbarFrameRepeater
            const uint32_t insertIdx = rootGrid.Children().Size() > 0 ? 1u : 0u;
            rootGrid.Children().InsertAt(insertIdx, newPill);
            tracked.appPill = winrt::make_weak(newPill);
            pill = newPill;
        }

        pill.CornerRadius(pillRadius);
        pill.BorderThickness(pillBorder);
        pill.Background(CreateLiquidGlassBrush(settings));
        pill.BorderBrush(CreateSpecularRimBrush(settings));

        // Mount D3D11 SwapChainPanel (real-time curved lens refraction) + subtle meniscus sheen inside pill
        if (!pill.Child())
        {
            winrt_ctrl::Grid pillHost;
            pillHost.IsHitTestVisible(false);

            auto refractionPanel = m_refractionEngine.GetOrCreatePanel(LensId::Taskbar);
            pillHost.Children().Append(refractionPanel);

            winrt_ctrl::Border sheen;
            sheen.IsHitTestVisible(false);
            sheen.CornerRadius(pillRadius);
            sheen.BorderThickness(winrt_xaml::Thickness{ 0.0, 0.0, 0.0, 0.0 });

            winrt_media::LinearGradientBrush overlayBrush;
            overlayBrush.StartPoint(winrt::Windows::Foundation::Point{ 0.5f, 0.0f });
            overlayBrush.EndPoint(winrt::Windows::Foundation::Point{ 0.5f, 1.0f });

            winrt_media::GradientStop s0;
            s0.Offset(0.0);
            s0.Color(winrt::Windows::UI::Color{ 14, 255, 255, 255 });

            winrt_media::GradientStop s1;
            s1.Offset(0.22);
            s1.Color(winrt::Windows::UI::Color{ 0, 255, 255, 255 });

            winrt_media::GradientStop s2;
            s2.Offset(0.78);
            s2.Color(winrt::Windows::UI::Color{ 0, 255, 255, 255 });

            winrt_media::GradientStop s3;
            s3.Offset(1.0);
            s3.Color(winrt::Windows::UI::Color{ 8, 255, 255, 255 });

            overlayBrush.GradientStops().Append(s0);
            overlayBrush.GradientStops().Append(s1);
            overlayBrush.GradientStops().Append(s2);
            overlayBrush.GradientStops().Append(s3);
            sheen.Background(overlayBrush);

            pillHost.Children().Append(sheen);
            pill.Child(pillHost);
        }
        else if (auto host = pill.Child().try_as<winrt_ctrl::Grid>())
        {
            for (auto child : host.Children())
            {
                if (auto sheen = child.try_as<winrt_ctrl::Border>())
                {
                    sheen.CornerRadius(pillRadius);
                }
            }
        }

        if (!tracked.hasLayoutToken)
        {
            if (auto repeater = tracked.repeater.get())
            {
                auto weakFrame = tracked.frame;
                tracked.layoutUpdatedToken = repeater.LayoutUpdated(
                    [this, weakFrame](const winrt::Windows::Foundation::IInspectable&, const winrt::Windows::Foundation::IInspectable&)
                    {
                        if (!m_lastSettings.enabled)
                        {
                            return;
                        }
                        auto strongFrame = weakFrame.get();
                        if (!strongFrame)
                        {
                            return;
                        }
                        try
                        {
                            for (auto& item : m_taskbars)
                            {
                                if (auto f = item.frame.get(); f && f == strongFrame)
                                {
                                    UpdateUnifiedLayout(m_lastSettings);
                                    break;
                                }
                            }
                        }
                        catch (...)
                        {
                        }
                    });
                tracked.hasLayoutToken = true;
            }
        }
    }
}

void VisualTreeStyler::RestoreTracked(TrackedTaskbar& tracked)
{
    if (tracked.hasLayoutToken)
    {
        if (auto repeater = tracked.repeater.get())
        {
            repeater.LayoutUpdated(tracked.layoutUpdatedToken);
        }
        tracked.hasLayoutToken = false;
    }

    if (auto repeater = tracked.repeater.get())
    {
        const int32_t count = winrt_media::VisualTreeHelper::GetChildrenCount(repeater);
        for (int32_t i = 0; i < count; ++i)
        {
            if (auto child = winrt_media::VisualTreeHelper::GetChild(repeater, i).try_as<winrt_xaml::FrameworkElement>())
            {
                child.RenderTransform(nullptr);
            }
        }
    }
    tracked.lastAppShiftX = 0.0;
    tracked.lastPillLeft = -1.0;
    tracked.lastPillWidth = -1.0;

    if (auto pill = tracked.appPill.get())
    {
        if (auto container = tracked.container.get())
        {
            if (auto rootGrid = container.try_as<winrt_ctrl::Grid>())
            {
                uint32_t idx = 0;
                if (rootGrid.Children().IndexOf(pill, idx))
                {
                    rootGrid.Children().RemoveAt(idx);
                }
            }
        }
        tracked.appPill = nullptr;
    }

    for (auto& bg : tracked.hiddenBackgrounds)
    {
        if (auto el = bg.element.get())
        {
            el.Opacity(bg.originalOpacity);
        }
    }

    RestoreElementStyle(tracked.appTrayTarget.get(), tracked.savedAppTray);
    RestoreElementStyle(tracked.systemTrayTarget.get(), tracked.savedSystemTray);

    auto container = tracked.container.get();
    if (!container)
    {
        container = tracked.frame.get();
    }
    RestoreElementStyle(container, tracked.savedContainer);
}

void VisualTreeStyler::TrackSystemTrayElement(
    const winrt_xaml::FrameworkElement& element,
    const LiquidBarSettings& settings)
{
    if (!element)
    {
        return;
    }

    // Walk up VisualTreeHelper::GetParent to find SystemTray.SystemTrayFrame and its top-most Grid.
    // Ignore overflow popup (NotificationAreaOverflow / OverflowRootGrid).
    winrt_xaml::FrameworkElement highestGrid{ nullptr };
    winrt_xaml::FrameworkElement sysTrayFrame{ nullptr };
    winrt_xaml::DependencyObject cur = element;
    for (int step = 0; step < 32 && cur; ++step)
    {
        const std::wstring cls = std::wstring(winrt::get_class_name(cur));
        if (cls == L"SystemTray.NotificationAreaOverflow")
        {
            return;
        }
        if (auto fe = cur.try_as<winrt_xaml::FrameworkElement>())
        {
            if (fe.Name() == L"OverflowRootGrid")
            {
                return;
            }
            if (cls == L"SystemTray.SystemTrayFrame")
            {
                sysTrayFrame = fe;
            }
        }
        if (auto grid = cur.try_as<winrt_ctrl::Grid>())
        {
            highestGrid = grid;
        }
        cur = winrt_media::VisualTreeHelper::GetParent(cur);
    }

    if (!highestGrid || !sysTrayFrame)
    {
        return;
    }

    const std::wstring elClass = std::wstring(winrt::get_class_name(element));
    const bool isLeafTrayIcon =
        elClass == L"SystemTray.BatteryIconContent" ||
        elClass == L"SystemTray.TextIconContent" ||
        elClass == L"SystemTray.LanguageTextIconContent" ||
        elClass == L"SystemTray.DateTimeIconContent";

    if (isLeafTrayIcon)
    {
        HookDockHoverAnimation(element);
    }

    PruneExpired();
    for (auto& existing : m_systemTrays)
    {
        if (auto g = existing.rootGrid.get())
        {
            if (g == highestGrid)
            {
                if (settings.enabled)
                {
                    ApplyToSystemTray(existing, settings);
                    UpdateUnifiedLayout(settings);
                }
                return;
            }
        }
    }

    TrackedSystemTray tray;
    tray.rootGrid = winrt::make_weak(highestGrid);
    tray.trayFrame = winrt::make_weak(sysTrayFrame);
    if (settings.enabled)
    {
        ApplyToSystemTray(tray, settings);
    }
    m_systemTrays.push_back(std::move(tray));
    if (settings.enabled)
    {
        UpdateUnifiedLayout(settings);
    }
}

namespace
{

void CollectSystemTrayIconBounds(
    const winrt_xaml::DependencyObject& node,
    const winrt_xaml::FrameworkElement& root,
    double& minX,
    double& maxX,
    bool& foundAny,
    int depth)
{
    if (!node || depth > 10)
    {
        return;
    }

    if (auto fe = node.try_as<winrt_xaml::FrameworkElement>())
    {
        const std::wstring cls = std::wstring(winrt::get_class_name(fe));
        const std::wstring nm = std::wstring(fe.Name());
        if (cls == L"SystemTray.IconView" || nm == L"SystemTrayIcon")
        {
            if (fe.Visibility() == winrt_xaml::Visibility::Visible)
            {
                const double w = fe.ActualWidth();
                const double h = fe.ActualHeight();
                if (w > 0.0 && h > 0.0)
                {
                    try
                    {
                        auto tr = fe.TransformToVisual(root);
                        const auto pt = tr.TransformPoint(winrt::Windows::Foundation::Point{ 0.0f, 0.0f });
                        minX = (std::min)(minX, static_cast<double>(pt.X));
                        maxX = (std::max)(maxX, static_cast<double>(pt.X) + w);
                        foundAny = true;
                    }
                    catch (...)
                    {
                    }
                }
            }
        }
        return;
    }

    const int32_t count = winrt_media::VisualTreeHelper::GetChildrenCount(node);
    for (int32_t i = 0; i < count; ++i)
    {
        if (auto child = winrt_media::VisualTreeHelper::GetChild(node, i))
        {
            CollectSystemTrayIconBounds(child, root, minX, maxX, foundAny, depth + 1);
        }
    }
}

bool IsTransparentSolidBrush(const winrt_media::Brush& brush)
{
    if (!brush)
    {
        return true;
    }
    if (auto scb = brush.try_as<winrt_media::SolidColorBrush>())
    {
        return scb.Color().A == 0;
    }
    return false;
}

void GuardNoHoverBackground(
    const winrt_xaml::DependencyObject& node,
    std::vector<SavedBackgroundElement>& hidden,
    std::vector<PropertyGuardEntry>& guards,
    int depth)
{
    if (!node || depth > 10)
    {
        return;
    }

    if (auto fe = node.try_as<winrt_xaml::FrameworkElement>())
    {
        const std::wstring nm = std::wstring(fe.Name());
        if (nm == L"BackgroundElement" || nm == L"BackgroundFill" ||
            nm == L"BackgroundStroke" || nm == L"BackgroundBorder" ||
            nm == L"HoverBackground")
        {
            const bool already = std::any_of(hidden.begin(), hidden.end(),
                [&fe](const SavedBackgroundElement& s) {
                    auto el = s.element.get();
                    return el && el == fe;
                });
            if (!already)
            {
                SavedBackgroundElement s;
                s.element = winrt::make_weak(fe.as<winrt_xaml::UIElement>());
                s.originalOpacity = fe.Opacity();
                hidden.push_back(std::move(s));
            }
            fe.Opacity(0.0);
        }
    }

    auto attachGuard = [&guards](const winrt_xaml::DependencyObject& obj, const winrt_xaml::DependencyProperty& prop, auto setter)
    {
        const bool already = std::any_of(guards.begin(), guards.end(),
            [&obj, &prop](const PropertyGuardEntry& g) {
                auto t = g.target.get();
                return t && t == obj && g.property == prop;
            });
        if (already)
        {
            return;
        }

        setter(obj);
        const int64_t tok = obj.RegisterPropertyChangedCallback(
            prop,
            [setter](const winrt_xaml::DependencyObject& sender, const winrt_xaml::DependencyProperty&)
            {
                try { setter(sender); } catch (...) {}
            });

        PropertyGuardEntry entry;
        entry.target = winrt::make_weak(obj);
        entry.property = prop;
        entry.token = tok;
        guards.push_back(std::move(entry));
    };

    if (auto bdr = node.try_as<winrt_ctrl::Border>())
    {
        attachGuard(bdr, winrt_ctrl::Border::BackgroundProperty(), [](const winrt_xaml::DependencyObject& d) {
            if (auto b = d.try_as<winrt_ctrl::Border>())
            {
                if (!IsTransparentSolidBrush(b.Background()))
                {
                    b.Background(winrt_media::SolidColorBrush{ winrt::Windows::UI::Color{ 0, 0, 0, 0 } });
                }
                b.BorderBrush(nullptr);
            }
        });
    }
    else if (auto ctrl = node.try_as<winrt_ctrl::Control>())
    {
        attachGuard(ctrl, winrt_ctrl::Control::BackgroundProperty(), [](const winrt_xaml::DependencyObject& d) {
            if (auto c = d.try_as<winrt_ctrl::Control>())
            {
                if (!IsTransparentSolidBrush(c.Background()))
                {
                    c.Background(winrt_media::SolidColorBrush{ winrt::Windows::UI::Color{ 0, 0, 0, 0 } });
                }
                c.BorderBrush(nullptr);
            }
        });
    }

    const int32_t count = winrt_media::VisualTreeHelper::GetChildrenCount(node);
    for (int32_t i = 0; i < count; ++i)
    {
        if (auto child = winrt_media::VisualTreeHelper::GetChild(node, i))
        {
            GuardNoHoverBackground(child, hidden, guards, depth + 1);
        }
    }
}

} // namespace

void VisualTreeStyler::UpdateSysTrayPillBounds(TrackedSystemTray& tray, const LiquidBarSettings& settings)
{
    auto pill = tray.trayPill.get();
    auto rootGrid = tray.rootGrid.get();
    if (!pill || !rootGrid)
    {
        return;
    }

    double minX = (std::numeric_limits<double>::max)();
    double maxX = 0.0;
    bool foundAny = false;
    CollectSystemTrayIconBounds(rootGrid, rootGrid, minX, maxX, foundAny, 0);

    if (!foundAny || maxX <= minX)
    {
        pill.Visibility(winrt_xaml::Visibility::Collapsed);
        return;
    }

    const double padX = static_cast<double>(std::max(0.0f, settings.dockPaddingX));
    const double left = std::max(0.0, minX - padX);
    const double width = (maxX - minX) + (2.0 * padX);

    pill.Visibility(winrt_xaml::Visibility::Visible);
    if (std::abs(left - tray.lastPillLeft) >= 0.5 || std::abs(width - tray.lastPillWidth) >= 0.5)
    {
        tray.lastPillLeft = left;
        tray.lastPillWidth = width;
        pill.Width(width);
        pill.Margin(winrt_xaml::Thickness{
            left,
            static_cast<double>(settings.marginTop),
            0.0,
            static_cast<double>(settings.marginBottom)
        });
    }
}

void VisualTreeStyler::UpdateUnifiedLayout(const LiquidBarSettings& settings)
{
    if (!settings.enabled)
    {
        return;
    }
    try
    {

    // Unified single centered dock pill using layout ActualOffset() (immune to RenderTransform feedback!)
    if (!settings.splitPills && !m_taskbars.empty() && !m_systemTrays.empty())
    {
        auto& tracked = m_taskbars.front();
        auto& tray = m_systemTrays.front();

        auto frame = tracked.frame.get();
        auto repeater = tracked.repeater.get();
        auto pill = tracked.appPill.get();
        auto sysRoot = tray.rootGrid.get();
        auto sysFrame = tray.trayFrame.get();

        if (frame && repeater && pill && sysRoot && sysFrame)
        {
            if (auto sysPill = tray.trayPill.get())
            {
                sysPill.Visibility(winrt_xaml::Visibility::Collapsed);
            }

            const double screenW = frame.ActualWidth();
            if (screenW <= 0.0)
            {
                return;
            }

            // 1. Measure layout-only bounds (ActualOffset().X) of LaunchListButton + visible non-recycled TaskListButtons
            const double repeaterOffsetX = static_cast<double>(repeater.ActualOffset().x);
            double startButtonX = -1.0;
            double widgetsRight = 0.0;
            std::vector<std::pair<winrt_xaml::FrameworkElement, double>> candidates;

            const int32_t count = winrt_media::VisualTreeHelper::GetChildrenCount(repeater);
            for (int32_t i = 0; i < count; ++i)
            {
                auto child = winrt_media::VisualTreeHelper::GetChild(repeater, i).try_as<winrt_xaml::FrameworkElement>();
                if (!child || child.Visibility() != winrt_xaml::Visibility::Visible || child.Opacity() <= 0.05)
                {
                    continue;
                }
                const std::wstring cls = std::wstring(winrt::get_class_name(child));
                const std::wstring nm = std::wstring(child.Name());
                const double w = child.ActualWidth();
                if (w < 10.0)
                {
                    continue;
                }

                const double rawX = repeaterOffsetX + static_cast<double>(child.ActualOffset().x);
                if (cls == L"Taskbar.AugmentedEntryPointButton" || nm == L"AugmentedEntryPointButton")
                {
                    if (rawX < screenW * 0.35)
                    {
                        widgetsRight = (std::max)(widgetsRight, rawX + w);
                    }
                    continue;
                }

                const bool isStart = (nm == L"LaunchListButton" || nm == L"StartButton");
                if (isStart)
                {
                    startButtonX = (startButtonX < 0.0) ? rawX : (std::min)(startButtonX, rawX);
                }
                candidates.emplace_back(child, rawX);
            }

            double appRawMinX = (std::numeric_limits<double>::max)();
            double appRawMaxX = 0.0;
            bool foundApp = false;
            std::vector<winrt_xaml::FrameworkElement> appItems;

            for (auto& [child, rawX] : candidates)
            {
                // Ignore recycled ItemsRepeater items parked at x=0 to the left of Start
                if (startButtonX >= 0.0 && rawX < startButtonX - 2.0)
                {
                    continue;
                }
                const double w = child.ActualWidth();
                appRawMinX = (std::min)(appRawMinX, rawX);
                appRawMaxX = (std::max)(appRawMaxX, rawX + w);
                appItems.push_back(child);
                foundApp = true;
            }

            // 2. Measure layout-only bounds (ActualOffset().X) of SystemTrayFrame inside its 1536px Grid
            const double sysRawMinX = static_cast<double>(sysFrame.ActualOffset().x);
            const double wSys = sysFrame.ActualWidth();
            const bool foundSys = (wSys >= 30.0 && wSys <= screenW * 0.5);

            const double wApp = foundApp ? (appRawMaxX - appRawMinX) : 0.0;
            if (foundApp && foundSys && wApp >= 30.0 && wApp <= screenW - 24.0)
            {
                const double gap = static_cast<double>(std::max(0.0f, settings.pillGap));
                const double padX = static_cast<double>(std::max(0.0f, settings.dockPaddingX));

                const double totalContentW = wApp + gap + wSys;
                const double totalPillW = (std::min)(screenW - 8.0, totalContentW + (2.0 * padX));
                double targetAppLeft = std::max(padX, (screenW - totalContentW) * 0.5);
                if (widgetsRight > 0.0 && targetAppLeft - padX < widgetsRight + 6.0)
                {
                    const double shifted = widgetsRight + 6.0 + padX;
                    if (shifted + totalContentW + padX <= screenW - 4.0)
                    {
                        targetAppLeft = shifted;
                    }
                }
                const double targetSysLeft = targetAppLeft + wApp + gap;

                const double newAppShiftX = targetAppLeft - appRawMinX;
                const double newSysShiftX = targetSysLeft - sysRawMinX;

                // Apply GPU TranslateTransform to app items only when changed >= 0.5px or not yet at target X
                if (std::abs(newAppShiftX - tracked.lastAppShiftX) >= 0.5)
                {
                    tracked.lastAppShiftX = newAppShiftX;
                }
                for (auto& item : appItems)
                {
                    HookDockHoverAnimation(item);
                    auto existingTx = item.RenderTransform().try_as<winrt_media::TranslateTransform>();
                    if (!existingTx || std::abs(existingTx.X() - tracked.lastAppShiftX) >= 0.5)
                    {
                        winrt_media::TranslateTransform tx;
                        tx.X(tracked.lastAppShiftX);
                        item.RenderTransform(tx);
                    }
                }

                // Apply GPU TranslateTransform to SystemTrayFrame only when changed >= 0.5px or not yet at target X
                auto existingSysTx = sysFrame.RenderTransform().try_as<winrt_media::TranslateTransform>();
                if (std::abs(newSysShiftX - tray.lastSysShiftX) >= 0.5 ||
                    !existingSysTx ||
                    std::abs(existingSysTx.X() - newSysShiftX) >= 0.5)
                {
                    tray.lastSysShiftX = newSysShiftX;
                    winrt_media::TranslateTransform tx;
                    tx.X(newSysShiftX);
                    sysFrame.RenderTransform(tx);
                }

                UpdateQuickAnchor(sysFrame);

                const double pillLeft = std::max(0.0, targetAppLeft - padX);
                pill.Visibility(winrt_xaml::Visibility::Visible);
                if (std::abs(pillLeft - tracked.lastPillLeft) >= 0.5 ||
                    std::abs(totalPillW - tracked.lastPillWidth) >= 0.5)
                {
                    tracked.lastPillLeft = pillLeft;
                    tracked.lastPillWidth = totalPillW;
                    pill.Width(totalPillW);
                    pill.Margin(winrt_xaml::Thickness{
                        pillLeft,
                        static_cast<double>(settings.marginTop),
                        0.0,
                        static_cast<double>(settings.marginBottom)
                    });

                    // Sync physical screen coordinates to D3D11 RefractionEngine
                    if (HWND hTray = FindWindowW(L"Shell_TrayWnd", nullptr))
                    {
                        RECT trayRect{};
                        if (GetWindowRect(hTray, &trayRect))
                        {
                            const float dpiScale = static_cast<float>(GetDpiForWindow(hTray)) / 96.0f;
                            const float pillH = std::max(
                                16.0f,
                                static_cast<float>(frame.ActualHeight()) - settings.marginTop - settings.marginBottom);

                            // The refraction panel sits inside the pill's border, so inset by it
                            const float border = std::max(0.0f, settings.borderThickness);

                            PillScreenRect sr{};
                            sr.x = (static_cast<float>(pillLeft) + border) * dpiScale;
                            sr.y = (settings.marginTop + border) * dpiScale;
                            sr.width = (static_cast<float>(totalPillW) - 2.0f * border) * dpiScale;
                            sr.height = (pillH - 2.0f * border) * dpiScale;
                            sr.cornerRadius = std::max(0.0f, settings.cornerRadius - border) * dpiScale;
                            sr.dpiScale = dpiScale;
                            sr.tintOpacity = std::clamp(settings.tintOpacity, 0.0f, 0.35f);
                            sr.darkMode = settings.darkMode;
                            m_refractionEngine.UpdatePillRect(LensId::Taskbar, sr);
                        }
                    }
                }
            }
        }
        return;
    }

    for (auto& tracked : m_taskbars)
    {
        UpdateAppPillBounds(tracked, settings);
    }
    for (auto& tray : m_systemTrays)
    {
        if (auto sysFrame = tray.trayFrame.get(); sysFrame && std::abs(tray.lastSysShiftX) > 0.1)
        {
            sysFrame.RenderTransform(nullptr);
            tray.lastSysShiftX = 0.0;
        }
        UpdateSysTrayPillBounds(tray, settings);
    }
    }
    catch (...)
    {
    }
}

void VisualTreeStyler::ApplyToSystemTray(TrackedSystemTray& tray, const LiquidBarSettings& settings)
{
    auto rootEl = tray.rootGrid.get();
    if (!rootEl)
    {
        return;
    }

    auto rootGrid = rootEl.try_as<winrt_ctrl::Grid>();
    if (!rootGrid)
    {
        return;
    }

    if (auto sysFrame = tray.trayFrame.get())
    {
        GuardNoHoverBackground(sysFrame, tray.hiddenBackgrounds, tray.bgGuards, 0);

        // Override pointer-over / pressed button brush resources on SystemTrayFrame so no hover box renders
        try
        {
            winrt_media::SolidColorBrush transparentBrush{ winrt::Windows::UI::Color{ 0, 0, 0, 0 } };
            auto res = sysFrame.Resources();
            static constexpr wchar_t const* kHoverKeys[] = {
                L"ButtonBackgroundPointerOver",
                L"ButtonBackgroundPressed",
                L"ToggleButtonBackgroundPointerOver",
                L"ToggleButtonBackgroundPressed",
                L"ToggleButtonBackgroundCheckedPointerOver",
                L"ToggleButtonBackgroundCheckedPressed"
            };
            for (const wchar_t* key : kHoverKeys)
            {
                res.Insert(winrt::box_value(key), transparentBrush);
            }
        }
        catch (...)
        {
        }
    }

    const double r = static_cast<double>(std::max(0.0f, settings.cornerRadius));
    const winrt_xaml::CornerRadius pillRadius{ r, r, r, r };
    const double t = static_cast<double>(std::max(0.0f, settings.borderThickness));
    const winrt_xaml::Thickness pillBorder{ t, t, t, t };

    auto pill = tray.trayPill.get();
    if (!pill)
    {
        winrt_ctrl::Border newPill;
        newPill.Name(L"ShellixSysTrayPill");
        newPill.IsHitTestVisible(false);
        newPill.HorizontalAlignment(winrt_xaml::HorizontalAlignment::Left);
        newPill.VerticalAlignment(winrt_xaml::VerticalAlignment::Stretch);

        rootGrid.Children().InsertAt(0, newPill);
        tray.trayPill = winrt::make_weak(newPill);
        pill = newPill;
    }

    pill.CornerRadius(pillRadius);
    pill.BorderThickness(pillBorder);
    pill.Background(CreateLiquidGlassBrush(settings));
    pill.BorderBrush(CreateSpecularRimBrush(settings));

    if (!tray.hasLayoutToken)
    {
        auto weakGrid = tray.rootGrid;
        tray.layoutUpdatedToken = rootGrid.LayoutUpdated(
            [this, weakGrid](const winrt::Windows::Foundation::IInspectable&, const winrt::Windows::Foundation::IInspectable&)
            {
                if (!m_lastSettings.enabled)
                {
                    return;
                }
                auto strongGrid = weakGrid.get();
                if (!strongGrid)
                {
                    return;
                }
                try
                {
                    for (auto& item : m_systemTrays)
                    {
                        if (auto g = item.rootGrid.get(); g && g == strongGrid)
                        {
                            UpdateUnifiedLayout(m_lastSettings);
                            break;
                        }
                    }
                }
                catch (...)
                {
                }
            });
        tray.hasLayoutToken = true;
    }
}

void VisualTreeStyler::RestoreSystemTray(TrackedSystemTray& tray)
{
    if (tray.hasLayoutToken)
    {
        if (auto rootEl = tray.rootGrid.get())
        {
            rootEl.LayoutUpdated(tray.layoutUpdatedToken);
        }
        tray.hasLayoutToken = false;
    }

    for (auto& g : tray.bgGuards)
    {
        if (auto t = g.target.get())
        {
            t.UnregisterPropertyChangedCallback(g.property, g.token);
        }
    }
    tray.bgGuards.clear();

    for (auto& bg : tray.hiddenBackgrounds)
    {
        if (auto el = bg.element.get())
        {
            el.Opacity(bg.originalOpacity);
        }
    }
    tray.hiddenBackgrounds.clear();

    if (auto sysFrame = tray.trayFrame.get())
    {
        sysFrame.RenderTransform(nullptr);
    }
    tray.lastSysShiftX = 0.0;
    tray.lastPillLeft = -1.0;
    tray.lastPillWidth = -1.0;

    if (auto pill = tray.trayPill.get())
    {
        if (auto rootEl = tray.rootGrid.get())
        {
            if (auto rootGrid = rootEl.try_as<winrt_ctrl::Grid>())
            {
                uint32_t idx = 0;
                if (rootGrid.Children().IndexOf(pill, idx))
                {
                    rootGrid.Children().RemoveAt(idx);
                }
            }
        }
        tray.trayPill = nullptr;
    }
}

void VisualTreeStyler::HookDockHoverAnimation(const winrt_xaml::FrameworkElement& element)
{
    if (!element)
    {
        return;
    }

    for (const auto& existing : m_hoverItems)
    {
        if (auto el = existing.element.get(); el && el == element)
        {
            return;
        }
    }

    HoverAnimatedItem entry;
    entry.element = winrt::make_weak(element);

    // Animate the first inner visual child so we NEVER conflict with element's RenderTransform(TranslateTransform)
    auto getAnimTarget = [](const winrt_xaml::FrameworkElement& outer) -> winrt_xaml::FrameworkElement {
        if (winrt_media::VisualTreeHelper::GetChildrenCount(outer) > 0)
        {
            if (auto inner = winrt_media::VisualTreeHelper::GetChild(outer, 0).try_as<winrt_xaml::FrameworkElement>())
            {
                return inner;
            }
        }
        return outer;
    };

    auto weakEl = entry.element;
    entry.enteredToken = element.PointerEntered(
        [weakEl, getAnimTarget](const winrt::Windows::Foundation::IInspectable&, const winrt_xaml::Input::PointerRoutedEventArgs&)
        {
            try
            {
            auto fe = weakEl.get();
            if (!fe)
            {
                return;
            }
            auto target = getAnimTarget(fe);
                winrt_host::ElementCompositionPreview::SetIsTranslationEnabled(target, true);
                auto visual = winrt_host::ElementCompositionPreview::GetElementVisual(target);
                visual.Properties().InsertVector3(
                    L"Translation",
                    winrt::Windows::Foundation::Numerics::float3{ 0.0f, 0.0f, 0.0f });
                auto compositor = visual.Compositor();

                const float w = static_cast<float>(target.ActualWidth());
                const float h = static_cast<float>(target.ActualHeight());
                visual.CenterPoint(winrt::Windows::Foundation::Numerics::float3{ w * 0.5f, h * 0.65f, 0.0f });

                auto easeOut = compositor.CreateCubicBezierEasingFunction(
                    winrt::Windows::Foundation::Numerics::float2{ 0.22f, 1.0f },
                    winrt::Windows::Foundation::Numerics::float2{ 0.36f, 1.0f });

                // Smooth macOS dock magnification
                auto scaleAnim = compositor.CreateVector3KeyFrameAnimation();
                scaleAnim.Duration(std::chrono::milliseconds(220));
                scaleAnim.InsertKeyFrame(
                    1.0f,
                    winrt::Windows::Foundation::Numerics::float3{ 1.16f, 1.16f, 1.0f },
                    easeOut);
                visual.StartAnimation(L"Scale", scaleAnim);

                // Ultra-smooth sinusoidal bounce while pointer stays hovered
                auto easeInOut = compositor.CreateCubicBezierEasingFunction(
                    winrt::Windows::Foundation::Numerics::float2{ 0.45f, 0.05f },
                    winrt::Windows::Foundation::Numerics::float2{ 0.55f, 0.95f });

                auto bounceAnim = compositor.CreateScalarKeyFrameAnimation();
                bounceAnim.Duration(std::chrono::milliseconds(1100));
                bounceAnim.IterationBehavior(winrt_comp::AnimationIterationBehavior::Forever);
                bounceAnim.InsertKeyFrame(0.0f, 0.0f);
                bounceAnim.InsertKeyFrame(0.50f, -3.2f, easeInOut);
                bounceAnim.InsertKeyFrame(1.0f, 0.0f, easeInOut);
                visual.StartAnimation(L"Translation.Y", bounceAnim);
            }
            catch (...)
            {
            }
        });

    entry.exitedToken = element.PointerExited(
        [weakEl, getAnimTarget](const winrt::Windows::Foundation::IInspectable&, const winrt_xaml::Input::PointerRoutedEventArgs&)
        {
            try
            {
            auto fe = weakEl.get();
            if (!fe)
            {
                return;
            }
            auto target = getAnimTarget(fe);
                winrt_host::ElementCompositionPreview::SetIsTranslationEnabled(target, true);
                auto visual = winrt_host::ElementCompositionPreview::GetElementVisual(target);
                auto compositor = visual.Compositor();

                auto easeOut = compositor.CreateCubicBezierEasingFunction(
                    winrt::Windows::Foundation::Numerics::float2{ 0.22f, 1.0f },
                    winrt::Windows::Foundation::Numerics::float2{ 0.36f, 1.0f });

                auto scaleAnim = compositor.CreateVector3KeyFrameAnimation();
                scaleAnim.Duration(std::chrono::milliseconds(220));
                scaleAnim.InsertKeyFrame(
                    1.0f,
                    winrt::Windows::Foundation::Numerics::float3{ 1.0f, 1.0f, 1.0f },
                    easeOut);
                visual.StartAnimation(L"Scale", scaleAnim);

                auto transAnim = compositor.CreateScalarKeyFrameAnimation();
                transAnim.Duration(std::chrono::milliseconds(220));
                transAnim.InsertKeyFrame(1.0f, 0.0f, easeOut);
                visual.StartAnimation(L"Translation.Y", transAnim);
            }
            catch (...)
            {
            }
        });

    m_hoverItems.push_back(std::move(entry));
}

void VisualTreeStyler::UnhookAllHoverAnimations()
{
    for (auto& item : m_hoverItems)
    {
        if (auto fe = item.element.get())
        {
            fe.PointerEntered(item.enteredToken);
            fe.PointerExited(item.exitedToken);
            winrt_xaml::FrameworkElement target = fe;
            if (winrt_media::VisualTreeHelper::GetChildrenCount(fe) > 0)
            {
                if (auto inner = winrt_media::VisualTreeHelper::GetChild(fe, 0).try_as<winrt_xaml::FrameworkElement>())
                {
                    target = inner;
                }
            }
            try
            {
                auto visual = winrt_host::ElementCompositionPreview::GetElementVisual(target);
                visual.StopAnimation(L"Scale");
                visual.StopAnimation(L"Translation.Y");
                visual.Scale(winrt::Windows::Foundation::Numerics::float3{ 1.0f, 1.0f, 1.0f });
                visual.Properties().InsertVector3(
                    L"Translation",
                    winrt::Windows::Foundation::Numerics::float3{ 0.0f, 0.0f, 0.0f });
            }
            catch (...)
            {
            }
        }
    }
    m_hoverItems.clear();
}

void VisualTreeStyler::TrackOverflow(const winrt_ctrl::Border& background)
{
    if (auto current = m_overflow.background.get(); current && current == background && m_overflow.layoutUpdatedToken)
    {
        QueueOverflowUpdate();
        return;
    }

    RestoreOverflow();
    m_overflow.background = winrt::make_weak(background);
    if (!m_lastSettings.enabled)
    {
        return;
    }

    m_overflow.layoutUpdatedToken = background.LayoutUpdated(
        [this](const winrt::Windows::Foundation::IInspectable&, const winrt::Windows::Foundation::IInspectable&)
        {
            try
            {
                UpdateOverflow();
            }
            catch (...)
            {
                QueueOverflowUpdate();
            }
        });
    try
    {
        UpdateOverflow();
    }
    catch (...)
    {
        QueueOverflowUpdate();
    }
}

void VisualTreeStyler::QueueOverflowUpdate()
{
    auto background = m_overflow.background.get();
    if (!background || m_overflow.updatePending)
    {
        return;
    }

    m_overflow.updatePending = true;
    background.Dispatcher().RunAsync(
        winrt::Windows::UI::Core::CoreDispatcherPriority::High,
        [this]()
        {
            m_overflow.updatePending = false;
            // A failure here must leave the stock popup working
            try
            {
                UpdateOverflow();
            }
            catch (const winrt::hresult_error& e)
            {
                StylerLog(L"Overflow: failed hr=0x%08X %ls",
                    static_cast<unsigned>(e.code().value), e.message().c_str());
                try
                {
                    RestoreOverflow();
                }
                catch (...)
                {
                }
            }
        });
}

void VisualTreeStyler::UpdateOverflow()
{
    auto background = m_overflow.background.get();
    if (!background || !m_lastSettings.enabled)
    {
        return;
    }

    auto parent = winrt_media::VisualTreeHelper::GetParent(background).try_as<winrt_ctrl::Panel>();
    if (!parent)
    {
        return;
    }

    const double r = static_cast<double>(std::max(0.0f, m_lastSettings.cornerRadius));
    const winrt_xaml::CornerRadius overflowRadius{ r, r, r, r };
    const double t = static_cast<double>(std::max(0.0f, m_lastSettings.borderThickness));

    // Hide stock 8px background so its corners don't poke out behind the curved glass
    background.Opacity(0.0);

    if (!m_overflow.host.get())
    {
        uint32_t idx = 0;
        if (!parent.Children().IndexOf(background, idx))
        {
            return;
        }

        winrt_ctrl::Grid host;
        host.IsHitTestVisible(false);
        host.Margin(background.Margin());
        winrt_ctrl::Grid::SetRow(host, winrt_ctrl::Grid::GetRow(background));
        winrt_ctrl::Grid::SetColumn(host, winrt_ctrl::Grid::GetColumn(background));
        // The panel is reused, so detach it from a previous popup host first
        auto lensPanel = m_refractionEngine.GetOrCreatePanel(LensId::Overflow);
        if (auto oldHost = lensPanel.Parent().try_as<winrt_ctrl::Panel>())
        {
            uint32_t oldIdx = 0;
            if (oldHost.Children().IndexOf(lensPanel, oldIdx))
            {
                oldHost.Children().RemoveAt(oldIdx);
            }
        }
        host.Children().Append(lensPanel);

        winrt_ctrl::Border rim;
        rim.IsHitTestVisible(false);
        rim.CornerRadius(overflowRadius);
        rim.BorderThickness(winrt_xaml::Thickness{ t, t, t, t });
        rim.BorderBrush(CreateSpecularRimBrush(m_lastSettings));
        host.Children().Append(rim);

        // Right above the stock background, below the icons
        parent.Children().InsertAt(idx + 1, host);
        m_overflow.host = winrt::make_weak(host);
        m_overflow.lastRect = PillScreenRect{};
        StylerLog(L"Overflow: glass mounted");
    }
    else if (auto host = m_overflow.host.get())
    {
        // Rim is already mounted; avoid mutating its properties on every LayoutUpdated
    }

    HWND window = FindWindowW(RefractionEngine::WindowClass(LensId::Overflow), nullptr);
    if (!window || background.ActualWidth() <= 0.0 || background.ActualHeight() <= 0.0)
    {
        return;
    }

    try
    {
        const auto pt = background.TransformToVisual(nullptr).TransformPoint(
            winrt::Windows::Foundation::Point{ 0.0f, 0.0f });
        const float scale = static_cast<float>(GetDpiForWindow(window)) / 96.0f;
        const float border = static_cast<float>(t);

        PillScreenRect sr{};
        sr.x = pt.X * scale;
        sr.y = pt.Y * scale;
        sr.width = static_cast<float>(background.ActualWidth()) * scale;
        sr.height = static_cast<float>(background.ActualHeight()) * scale;
        sr.cornerRadius = std::max(0.0f, static_cast<float>(r) - border) * scale;
        sr.dpiScale = scale;
        sr.tintOpacity = std::clamp(m_lastSettings.tintOpacity, 0.0f, 0.35f);
        sr.darkMode = m_lastSettings.darkMode;

        const PillScreenRect& old = m_overflow.lastRect;
        if (sr.x != old.x || sr.y != old.y || sr.width != old.width || sr.height != old.height ||
            sr.cornerRadius != old.cornerRadius || sr.dpiScale != old.dpiScale ||
            sr.tintOpacity != old.tintOpacity || sr.darkMode != old.darkMode)
        {
            m_overflow.lastRect = sr;
            m_refractionEngine.UpdatePillRect(LensId::Overflow, sr);
        }
    }
    catch (...)
    {
    }
}

void VisualTreeStyler::RestoreOverflow()
{
    if (auto background = m_overflow.background.get())
    {
        background.Opacity(1.0);
        if (m_overflow.layoutUpdatedToken)
        {
            background.LayoutUpdated(m_overflow.layoutUpdatedToken);
        }
        if (auto host = m_overflow.host.get())
        {
            if (auto parent = winrt_media::VisualTreeHelper::GetParent(host).try_as<winrt_ctrl::Panel>())
            {
                uint32_t idx = 0;
                if (parent.Children().IndexOf(host, idx))
                {
                    parent.Children().RemoveAt(idx);
                }
            }
            host.Children().Clear();
        }
    }
    m_overflow.layoutUpdatedToken = {};
    m_overflow.host = nullptr;
    m_overflow.lastRect = PillScreenRect{};
}

void VisualTreeStyler::PruneExpired()
{
    m_taskbars.erase(
        std::remove_if(
            m_taskbars.begin(),
            m_taskbars.end(),
            [](const TrackedTaskbar& item) { return !item.frame.get(); }),
        m_taskbars.end());

    m_systemTrays.erase(
        std::remove_if(
            m_systemTrays.begin(),
            m_systemTrays.end(),
            [](const TrackedSystemTray& item) { return !item.rootGrid.get(); }),
        m_systemTrays.end());

    m_hoverItems.erase(
        std::remove_if(
            m_hoverItems.begin(),
            m_hoverItems.end(),
            [](const HoverAnimatedItem& item) { return !item.element.get(); }),
        m_hoverItems.end());
}

} // namespace shellix