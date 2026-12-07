#pragma once

#include <Windows.h>
#include <d2d1.h>
#include <functional>

namespace lstart
{

struct PanelState
{
    bool barGlass = true;
    bool startMenu = true;
    bool centerDock = true;
    bool autoStart = true;
    bool autoHideActive = false;
    D2D1_COLOR_F accent = { 0.31f, 0.64f, 1.0f, 1.0f };
};

struct PanelCallbacks
{
    std::function<PanelState()> getState;
    std::function<void()> onToggleBar;
    std::function<void()> onToggleStart;
    std::function<void()> onToggleDock;
    std::function<void()> onToggleBoot;
    std::function<void()> onOpenTaskbarSettings;
    std::function<void()> onOpenStartMenu;
};

class GlassPanel
{
public:
    void Show(HINSTANCE hInst, const PanelCallbacks& cb);
    void Refresh();
    void Destroy();

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    bool InitGraphics();
    void Resize(UINT physW, UINT physH, float scale);
    void CaptureBackdrop();
    void Render();
    int  HitTest(float x, float y) const;

    HWND m_hwnd = nullptr;
    PanelCallbacks m_cb;
    float m_scale = 1.0f;
    UINT  m_w = 0, m_h = 0;
    RECT  m_capRect{};
    POINT m_snapOrigin{};
    int   m_hover = -1;
    bool  m_tracking = false;

    struct Impl;
    Impl* m_impl = nullptr;
};

} // namespace lstart
