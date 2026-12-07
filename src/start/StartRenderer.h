#pragma once

#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <map>
#include <string>

#include "StartModel.h"

namespace lstart
{

struct GlassParams
{
    float frost     = 0.04f;  // tint over clear refracted backdrop; LoadConfig overrides from taskbar tintOpacity
    float rimTop    = 0.58f;  // specular rim strength, shared with the taskbar's settings.json
    float rimBottom = 0.45f;
    bool  dark      = true;
    D2D1_COLOR_F accent = { 1.00f, 0.45f, 0.37f, 1.0f };
};

struct MorphState
{
    bool  active = false;
    float x = kPad;
    float y = kPad;
    float w = kPanelW;
    float h = kPanelH;
    float radius = kRadius;
    float uiAlpha = 1.0f;
    // Source blob (the Start button's glass). Smooth-unioned with the slab, gives the gooey neck.
    bool  blobOn = false;
    float blobX = 0, blobY = 0;      // centre, window DIPs
    float blobHW = 0, blobHH = 0;    // half size, DIPs
    float maskY = 1.0e6f;            // window DIP y: everything below is the real taskbar pill, kept transparent
    float blobR = 8.0f;              // blob corner radius, DIPs (small = flat top edge like the pill)
    float blobK = 20.0f;             // smooth-union radius, DIPs
};

// Draws one frame: liquid-glass slab (D3D11 shader over a desktop snapshot) and the UI
// on top of it (Direct2D / DirectWrite), presented through DirectComposition so the
// window is truly per-pixel transparent.
class Renderer
{
public:
    bool Init(HWND hwnd);

    // physW/physH in pixels; scale = physical pixels per DIP
    bool Resize(UINT physW, UINT physH, float scale);
    // Top-down 32bpp BGRA copy of the monitor that the Start window is on
    bool SetSnapshot(const void* bgra, UINT w, UINT h);
    // windowOrigin = window top-left inside the snapshot, in pixels
    void Render(const Ui& ui, const Model& model, const GlassParams& glass, POINT windowOrigin, const MorphState& morph = {});
    void SetVisual(float offsetY, float opacity);

    void ClearIcons() { m_icons.clear(); m_pinnedIcons.clear(); }
    bool HasPendingIcons() const { return m_pendingIcons; }
    bool IsUiAnimating() const { return m_uiAnimating; }
    void ResetWidgetAnim() { m_ringPct = 0.0f; m_memPct = 0.0f; }

private:
    struct Pal;

    void DrawUi(const Ui& ui, const Model& model, const GlassParams& glass);

    // Drawing helpers
    void FillRR(const R& r, float radius, D2D1_COLOR_F c);
    void StrokeRR(const R& r, float radius, D2D1_COLOR_F c, float width = 1.0f);
    void Text(const std::wstring& s, IDWriteTextFormat* f, const R& r, D2D1_COLOR_F c,
              DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING);
    void Glyph(wchar_t g, float size, const R& r, D2D1_COLOR_F c);
    void Scrim(const R& r, float radius, D2D1_COLOR_F c);
    void GelIcon(const R& r, D2D1_COLOR_F color, wchar_t glyph);
    void Arc(float cx, float cy, float radius, float a0, float a1, D2D1_COLOR_F c, float width);
    ID2D1Bitmap* Icon(const Model& model, int appIndex);
    ID2D1Bitmap* PinnedIcon(const Model& model, const std::wstring& target);
    IDWriteTextFormat* GlyphFormat(int size);

    Microsoft::WRL::ComPtr<ID3D11Device>           m_dev;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext>    m_ctx;
    Microsoft::WRL::ComPtr<IDXGIDevice>            m_dxgiDev;
    Microsoft::WRL::ComPtr<IDXGIFactory2>          m_factory;
    Microsoft::WRL::ComPtr<IDXGISwapChain1>        m_swap;
    Microsoft::WRL::ComPtr<IDCompositionDevice>    m_dcomp;
    Microsoft::WRL::ComPtr<IDCompositionTarget>    m_target;
    Microsoft::WRL::ComPtr<IDCompositionVisual>    m_visual;
    Microsoft::WRL::ComPtr<IDCompositionVisual3>   m_visual3;
    Microsoft::WRL::ComPtr<ID3D11VertexShader>     m_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader>      m_ps;
    Microsoft::WRL::ComPtr<ID3D11Buffer>           m_cb;
    Microsoft::WRL::ComPtr<ID3D11SamplerState>     m_sampler;
    Microsoft::WRL::ComPtr<ID3D11Texture2D>        m_snapTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_snapSrv;
    UINT m_snapW = 0, m_snapH = 0;

    Microsoft::WRL::ComPtr<ID2D1Factory1>          m_d2d;
    Microsoft::WRL::ComPtr<ID2D1Device>            m_d2dDev;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext>     m_dc;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush>   m_brush;
    Microsoft::WRL::ComPtr<ID2D1StrokeStyle>       m_roundCap;
    Microsoft::WRL::ComPtr<IDWriteFactory>         m_dw;
    Microsoft::WRL::ComPtr<IWICImagingFactory>     m_wic;
    Microsoft::WRL::ComPtr<IDWriteInlineObject>    m_ellipsis;

    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fTitle, m_fBody, m_fSemi, m_fSmall, m_fBig;
    std::map<int, Microsoft::WRL::ComPtr<IDWriteTextFormat>> m_glyphFmt;
    std::map<int, Microsoft::WRL::ComPtr<ID2D1Bitmap>>       m_icons;
    std::map<std::wstring, Microsoft::WRL::ComPtr<ID2D1Bitmap>> m_pinnedIcons;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> m_logoBmp;
    bool m_pendingIcons = false;

    UINT  m_w = 0, m_h = 0;
    float m_scale = 1.0f;
    bool  m_dark = false;
    D2D1_COLOR_F m_halo = { 0, 0, 0, 0 };  // soft contrast halo drawn behind text so it reads over any backdrop
    float m_snapLuma = 0.0f;

    // Smooth UI transition & hover interpolation state
    float m_navSlide = 0.0f;
    float m_ringPct = 0.0f;
    float m_memPct = 0.0f;
    std::map<uint64_t, float> m_hoverAnim;
    LARGE_INTEGER m_lastUiQpc{};
    LARGE_INTEGER m_qpcFreq{};
    bool m_uiAnimating = false;
};

} // namespace lstart