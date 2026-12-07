#pragma once

#include <Windows.h>
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include <inspectable.h>
#include <vector>
#include <string>

#include <winrt/base.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Media.h>

#include "Config.h"
#include "RefractionEngine.h"

namespace shellix
{

struct SavedBackgroundElement
{
    winrt::weak_ref<winrt::Windows::UI::Xaml::UIElement> element;
    double originalOpacity = 1.0;
};

struct SavedElementStyle
{
    bool captured = false;
    winrt::Windows::UI::Xaml::HorizontalAlignment originalHorizontalAlignment =
        winrt::Windows::UI::Xaml::HorizontalAlignment::Stretch;
    double originalWidth = 0.0;
    winrt::Windows::UI::Xaml::Thickness originalMargin{};
    winrt::Windows::UI::Xaml::Thickness originalPadding{};
    winrt::Windows::UI::Xaml::CornerRadius originalCornerRadius{};
    winrt::Windows::UI::Xaml::Thickness originalBorderThickness{};
    winrt::Windows::UI::Xaml::Media::Brush originalBackground{ nullptr };
    winrt::Windows::UI::Xaml::Media::Brush originalBorderBrush{ nullptr };
};

struct TrackedTaskbar
{
    winrt::weak_ref<winrt::Windows::UI::Xaml::FrameworkElement> frame;
    winrt::weak_ref<winrt::Windows::UI::Xaml::FrameworkElement> container;
    winrt::weak_ref<winrt::Windows::UI::Xaml::FrameworkElement> repeater;
    winrt::weak_ref<winrt::Windows::UI::Xaml::Controls::Border> appPill;
    winrt::weak_ref<winrt::Windows::UI::Xaml::FrameworkElement> appTrayTarget;
    winrt::weak_ref<winrt::Windows::UI::Xaml::FrameworkElement> systemTrayTarget;
    winrt::event_token layoutUpdatedToken{};
    bool hasLayoutToken = false;

    double lastAppShiftX = 0.0;
    double lastPillLeft = -1.0;
    double lastPillWidth = -1.0;

    SavedElementStyle savedContainer;
    SavedElementStyle savedAppTray;
    SavedElementStyle savedSystemTray;
    std::vector<SavedBackgroundElement> hiddenBackgrounds;
};

struct PropertyGuardEntry
{
    winrt::weak_ref<winrt::Windows::UI::Xaml::DependencyObject> target;
    winrt::Windows::UI::Xaml::DependencyProperty property{ nullptr };
    int64_t token = 0;
};

struct TrackedSystemTray
{
    winrt::weak_ref<winrt::Windows::UI::Xaml::FrameworkElement> rootGrid;
    winrt::weak_ref<winrt::Windows::UI::Xaml::FrameworkElement> trayFrame;
    winrt::weak_ref<winrt::Windows::UI::Xaml::Controls::Border> trayPill;
    winrt::event_token layoutUpdatedToken{};
    bool hasLayoutToken = false;

    double lastSysShiftX = 0.0;
    double lastPillLeft = -1.0;
    double lastPillWidth = -1.0;
    std::vector<SavedBackgroundElement> hiddenBackgrounds;
    std::vector<PropertyGuardEntry> bgGuards;
};

struct HoverAnimatedItem
{
    winrt::weak_ref<winrt::Windows::UI::Xaml::FrameworkElement> element;
    winrt::event_token enteredToken{};
    winrt::event_token exitedToken{};
};

struct TrackedOverflow
{
    winrt::weak_ref<winrt::Windows::UI::Xaml::Controls::Border> background;
    winrt::weak_ref<winrt::Windows::UI::Xaml::Controls::Grid> host;
    winrt::event_token layoutUpdatedToken{};
    PillScreenRect lastRect{};
    bool updatePending = false;
};

class VisualTreeStyler
{
public:
    void OnElementAdded(
        IInspectable* inspectable,
        LPCWSTR elementType,
        LPCWSTR elementName,
        const LiquidBarSettings& settings);

    void OnElementRemoved(const LiquidBarSettings& settings);

    void Apply(const LiquidBarSettings& settings);
    void Restore();

private:
    void TrackTaskbarFrame(
        const winrt::Windows::UI::Xaml::FrameworkElement& frame,
        const LiquidBarSettings& settings);

    void TrackSystemTrayElement(
        const winrt::Windows::UI::Xaml::FrameworkElement& element,
        const LiquidBarSettings& settings);

    void DiscoverTreeTargets(
        const winrt::Windows::UI::Xaml::DependencyObject& root,
        TrackedTaskbar& tracked,
        int depth);

    void ApplyToTracked(TrackedTaskbar& tracked, const LiquidBarSettings& settings);
    void ApplyToSystemTray(TrackedSystemTray& tray, const LiquidBarSettings& settings);
    void UpdateUnifiedLayout(const LiquidBarSettings& settings);
    void UpdateAppPillBounds(TrackedTaskbar& tracked, const LiquidBarSettings& settings);
    void UpdateSysTrayPillBounds(TrackedSystemTray& tray, const LiquidBarSettings& settings);
    void RestoreTracked(TrackedTaskbar& tracked);
    void RestoreSystemTray(TrackedSystemTray& tray);
    void HookDockHoverAnimation(const winrt::Windows::UI::Xaml::FrameworkElement& element);
    void UnhookAllHoverAnimations();
    void PruneExpired();
    void TrackOverflow(const winrt::Windows::UI::Xaml::Controls::Border& background);
    void QueueOverflowUpdate();
    void UpdateOverflow();
    void RestoreOverflow();

    TrackedOverflow m_overflow;

    LiquidBarSettings m_lastSettings{};

    static void CaptureElementStyle(
        const winrt::Windows::UI::Xaml::FrameworkElement& element,
        SavedElementStyle& outSaved);

    static void ApplyPillStyle(
        const winrt::Windows::UI::Xaml::FrameworkElement& element,
        SavedElementStyle& saved,
        const winrt::Windows::UI::Xaml::Thickness& margin,
        const winrt::Windows::UI::Xaml::Thickness& padding,
        const winrt::Windows::UI::Xaml::CornerRadius& radius,
        const winrt::Windows::UI::Xaml::Thickness& borderThickness,
        const winrt::Windows::UI::Xaml::Media::Brush& background,
        const winrt::Windows::UI::Xaml::Media::Brush& borderBrush,
        bool autoWidthCenter);

    static void RestoreElementStyle(
        const winrt::Windows::UI::Xaml::FrameworkElement& element,
        SavedElementStyle& saved);

    // Isolated brush factories so Phase 2 can swap in Win2D CompositionEffectBrush
    // (GaussianBlurEffect + SaturationEffect) without changing tree traversal.
    static winrt::Windows::UI::Xaml::Media::Brush CreateLiquidGlassBrush(
        const LiquidBarSettings& settings);

    static winrt::Windows::UI::Xaml::Media::Brush CreateSpecularRimBrush(
        const LiquidBarSettings& settings);

    static bool IsBackgroundElementName(const std::wstring& name);
    static bool IsAppTrayTarget(const std::wstring& name, const std::wstring& className);
    static bool IsSystemTrayTarget(const std::wstring& name, const std::wstring& className);
    static winrt::Windows::UI::Xaml::FrameworkElement FindRenderablePanel(
        const winrt::Windows::UI::Xaml::DependencyObject& root,
        int maxDepth);

    std::vector<TrackedTaskbar> m_taskbars;
    std::vector<TrackedSystemTray> m_systemTrays;
    std::vector<HoverAnimatedItem> m_hoverItems;
    RefractionEngine m_refractionEngine;
};

} // namespace shellix
