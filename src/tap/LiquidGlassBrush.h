#pragma once

#include <Windows.h>
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include <d2d1effects.h>
#include <windows.graphics.effects.interop.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Effects.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Xaml.Media.h>

namespace shellix
{

namespace abi_effects = ABI::Windows::Graphics::Effects;

class D2DTurbulenceEffect
    : public winrt::implements<
        D2DTurbulenceEffect,
        winrt::Windows::Graphics::Effects::IGraphicsEffect,
        winrt::Windows::Graphics::Effects::IGraphicsEffectSource,
        abi_effects::IGraphicsEffectD2D1Interop>
{
public:
    D2DTurbulenceEffect(float freqX, float freqY, uint32_t octaves, uint32_t seed)
        : m_freqX(freqX), m_freqY(freqY), m_octaves(octaves), m_seed(seed)
    {
    }

    winrt::hstring Name() const { return m_name; }
    void Name(winrt::hstring const& value) { m_name = value; }

    HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) override
    {
        if (!id) return E_POINTER;
        *id = CLSID_D2D1Turbulence;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(
        LPCWSTR, UINT*, abi_effects::GRAPHICS_EFFECT_PROPERTY_MAPPING*) override
    {
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) override
    {
        if (!count) return E_POINTER;
        *count = 6;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(
        UINT index, ABI::Windows::Foundation::IPropertyValue** value) override
    {
        if (!value) return E_POINTER;
        *value = nullptr;

        winrt::Windows::Foundation::IInspectable boxed;
        switch (index)
        {
        case D2D1_TURBULENCE_PROP_OFFSET:
        {
            float offset[2] = { 0.0f, 0.0f };
            boxed = winrt::Windows::Foundation::PropertyValue::CreateSingleArray(offset);
            break;
        }
        case D2D1_TURBULENCE_PROP_SIZE:
        {
            float size[2] = { 600.0f, 48.0f };
            boxed = winrt::Windows::Foundation::PropertyValue::CreateSingleArray(size);
            break;
        }
        case D2D1_TURBULENCE_PROP_BASE_FREQUENCY:
        {
            float freq[2] = { m_freqX, m_freqY };
            boxed = winrt::Windows::Foundation::PropertyValue::CreateSingleArray(freq);
            break;
        }
        case D2D1_TURBULENCE_PROP_NUM_OCTAVES:
            boxed = winrt::Windows::Foundation::PropertyValue::CreateUInt32(m_octaves);
            break;
        case D2D1_TURBULENCE_PROP_SEED:
            boxed = winrt::Windows::Foundation::PropertyValue::CreateInt32(static_cast<int32_t>(m_seed));
            break;
        case D2D1_TURBULENCE_PROP_NOISE:
            boxed = winrt::Windows::Foundation::PropertyValue::CreateUInt32(D2D1_TURBULENCE_NOISE_FRACTAL_SUM);
            break;
        default:
            return E_INVALIDARG;
        }
        *value = boxed.as<ABI::Windows::Foundation::IPropertyValue>().detach();
        return *value ? S_OK : E_FAIL;
    }

    HRESULT STDMETHODCALLTYPE GetSource(UINT, abi_effects::IGraphicsEffectSource** source) override
    {
        if (source) *source = nullptr;
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) override
    {
        if (!count) return E_POINTER;
        *count = 0;
        return S_OK;
    }

private:
    winrt::hstring m_name{ L"Turbulence" };
    float m_freqX = 0.008f;
    float m_freqY = 0.008f;
    uint32_t m_octaves = 2;
    uint32_t m_seed = 92;
};

class D2DGaussianBlurEffect
    : public winrt::implements<
        D2DGaussianBlurEffect,
        winrt::Windows::Graphics::Effects::IGraphicsEffect,
        winrt::Windows::Graphics::Effects::IGraphicsEffectSource,
        abi_effects::IGraphicsEffectD2D1Interop>
{
public:
    D2DGaussianBlurEffect(
        winrt::Windows::Graphics::Effects::IGraphicsEffectSource source,
        float blurAmount)
        : m_source(std::move(source)), m_blurAmount(blurAmount)
    {
    }

    winrt::hstring Name() const { return m_name; }
    void Name(winrt::hstring const& value) { m_name = value; }

    HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) override
    {
        if (!id) return E_POINTER;
        *id = CLSID_D2D1GaussianBlur;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(
        LPCWSTR name, UINT* index, abi_effects::GRAPHICS_EFFECT_PROPERTY_MAPPING* mapping) override
    {
        if (!name || !index || !mapping) return E_POINTER;
        if (wcscmp(name, L"BlurAmount") == 0)
        {
            *index = D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION;
            *mapping = abi_effects::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) override
    {
        if (!count) return E_POINTER;
        *count = 3;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(
        UINT index, ABI::Windows::Foundation::IPropertyValue** value) override
    {
        if (!value) return E_POINTER;
        *value = nullptr;

        winrt::Windows::Foundation::IInspectable boxed;
        switch (index)
        {
        case D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION:
            boxed = winrt::Windows::Foundation::PropertyValue::CreateSingle(m_blurAmount);
            break;
        case D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION:
            boxed = winrt::Windows::Foundation::PropertyValue::CreateUInt32(D2D1_GAUSSIANBLUR_OPTIMIZATION_BALANCED);
            break;
        case D2D1_GAUSSIANBLUR_PROP_BORDER_MODE:
            boxed = winrt::Windows::Foundation::PropertyValue::CreateUInt32(D2D1_BORDER_MODE_HARD);
            break;
        default:
            return E_INVALIDARG;
        }
        *value = boxed.as<ABI::Windows::Foundation::IPropertyValue>().detach();
        return *value ? S_OK : E_FAIL;
    }

    HRESULT STDMETHODCALLTYPE GetSource(UINT index, abi_effects::IGraphicsEffectSource** source) override
    {
        if (!source) return E_POINTER;
        *source = nullptr;
        if (index != 0 || !m_source) return E_INVALIDARG;
        *source = m_source.as<abi_effects::IGraphicsEffectSource>().detach();
        return *source ? S_OK : E_FAIL;
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) override
    {
        if (!count) return E_POINTER;
        *count = 1;
        return S_OK;
    }

private:
    winrt::hstring m_name{ L"Blur" };
    winrt::Windows::Graphics::Effects::IGraphicsEffectSource m_source{ nullptr };
    float m_blurAmount = 2.0f;
};

class D2DDisplacementMapEffect
    : public winrt::implements<
        D2DDisplacementMapEffect,
        winrt::Windows::Graphics::Effects::IGraphicsEffect,
        winrt::Windows::Graphics::Effects::IGraphicsEffectSource,
        abi_effects::IGraphicsEffectD2D1Interop>
{
public:
    D2DDisplacementMapEffect(
        winrt::Windows::Graphics::Effects::IGraphicsEffectSource source,
        winrt::Windows::Graphics::Effects::IGraphicsEffectSource displacement,
        float scale)
        : m_source(std::move(source))
        , m_displacement(std::move(displacement))
        , m_scale(scale)
    {
    }

    winrt::hstring Name() const { return m_name; }
    void Name(winrt::hstring const& value) { m_name = value; }

    HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) override
    {
        if (!id) return E_POINTER;
        *id = CLSID_D2D1DisplacementMap;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(
        LPCWSTR name, UINT* index, abi_effects::GRAPHICS_EFFECT_PROPERTY_MAPPING* mapping) override
    {
        if (!name || !index || !mapping) return E_POINTER;
        if (wcscmp(name, L"Scale") == 0)
        {
            *index = D2D1_DISPLACEMENTMAP_PROP_SCALE;
            *mapping = abi_effects::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) override
    {
        if (!count) return E_POINTER;
        *count = 3;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(
        UINT index, ABI::Windows::Foundation::IPropertyValue** value) override
    {
        if (!value) return E_POINTER;
        *value = nullptr;

        winrt::Windows::Foundation::IInspectable boxed;
        switch (index)
        {
        case D2D1_DISPLACEMENTMAP_PROP_SCALE:
            boxed = winrt::Windows::Foundation::PropertyValue::CreateSingle(m_scale);
            break;
        case D2D1_DISPLACEMENTMAP_PROP_X_CHANNEL_SELECT:
            boxed = winrt::Windows::Foundation::PropertyValue::CreateUInt32(D2D1_CHANNEL_SELECTOR_R);
            break;
        case D2D1_DISPLACEMENTMAP_PROP_Y_CHANNEL_SELECT:
            boxed = winrt::Windows::Foundation::PropertyValue::CreateUInt32(D2D1_CHANNEL_SELECTOR_G);
            break;
        default:
            return E_INVALIDARG;
        }
        *value = boxed.as<ABI::Windows::Foundation::IPropertyValue>().detach();
        return *value ? S_OK : E_FAIL;
    }

    HRESULT STDMETHODCALLTYPE GetSource(UINT index, abi_effects::IGraphicsEffectSource** source) override
    {
        if (!source) return E_POINTER;
        *source = nullptr;
        if (index == 0 && m_source)
        {
            *source = m_source.as<abi_effects::IGraphicsEffectSource>().detach();
            return *source ? S_OK : E_FAIL;
        }
        if (index == 1 && m_displacement)
        {
            *source = m_displacement.as<abi_effects::IGraphicsEffectSource>().detach();
            return *source ? S_OK : E_FAIL;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) override
    {
        if (!count) return E_POINTER;
        *count = 2;
        return S_OK;
    }

private:
    winrt::hstring m_name{ L"Displacement" };
    winrt::Windows::Graphics::Effects::IGraphicsEffectSource m_source{ nullptr };
    winrt::Windows::Graphics::Effects::IGraphicsEffectSource m_displacement{ nullptr };
    float m_scale = 36.0f;
};

struct PrebuiltCompositionBrush
    : winrt::Windows::UI::Xaml::Media::XamlCompositionBrushBaseT<PrebuiltCompositionBrush>
{
    explicit PrebuiltCompositionBrush(winrt::Windows::UI::Composition::CompositionBrush brush)
        : m_prebuilt(std::move(brush))
    {
    }

    void OnConnected()
    {
        if (!CompositionBrush() && m_prebuilt)
        {
            CompositionBrush(m_prebuilt);
        }
    }

    void OnDisconnected()
    {
        if (auto b = CompositionBrush())
        {
            b.Close();
            CompositionBrush(nullptr);
        }
        m_prebuilt = nullptr;
    }

private:
    winrt::Windows::UI::Composition::CompositionBrush m_prebuilt{ nullptr };
};

// Synchronously builds and validates the D2D1 DisplacementMap refraction brush.
// Returns nullptr if DWM rejects DisplacementMap on HostBackdropBrush (never renders black).
inline winrt::Windows::UI::Xaml::Media::Brush TryCreateRefractiveGlassBrush(
    const winrt::Windows::UI::Composition::Compositor& comp,
    float scale)
{
    try
    {
        winrt::Windows::UI::Composition::CompositionEffectSourceParameter sourceParam{ L"Backdrop" };
        auto turb = winrt::make<D2DTurbulenceEffect>(0.008f, 0.008f, 2u, 92u);
        auto blurredNoise = winrt::make<D2DGaussianBlurEffect>(turb, 2.0f);
        auto disp = winrt::make<D2DDisplacementMapEffect>(sourceParam, blurredNoise, scale);

        auto factory = comp.CreateEffectFactory(disp);
        auto effectBrush = factory.CreateBrush();
        effectBrush.SetSourceParameter(L"Backdrop", comp.CreateHostBackdropBrush());
        return winrt::make<PrebuiltCompositionBrush>(effectBrush);
    }
    catch (...)
    {
        return nullptr;
    }
}

} // namespace shellix
