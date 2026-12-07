#include <Windows.h>
#include <objbase.h>
#include <atomic>
#include <new>

#include "Config.h"
#include "LiquidBarTAP.h"

namespace
{

HMODULE g_hModule = nullptr;
std::atomic<long> g_moduleRefCount{ 0 };

class LiquidBarClassFactory final : public IClassFactory
{
public:
    LiquidBarClassFactory()
    {
        g_moduleRefCount.fetch_add(1, std::memory_order_relaxed);
    }

    ~LiquidBarClassFactory()
    {
        g_moduleRefCount.fetch_sub(1, std::memory_order_relaxed);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override
    {
        if (!ppvObject)
        {
            return E_POINTER;
        }
        *ppvObject = nullptr;

        if (riid == IID_IUnknown || riid == IID_IClassFactory)
        {
            *ppvObject = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return static_cast<ULONG>(m_refCount.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const long count = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (count == 0)
        {
            delete this;
        }
        return static_cast<ULONG>(count);
    }

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppvObject) override
    {
        if (!ppvObject)
        {
            return E_POINTER;
        }
        *ppvObject = nullptr;

        if (pUnkOuter != nullptr)
        {
            return CLASS_E_NOAGGREGATION;
        }

        auto* tap = new (std::nothrow) shellix::LiquidBarTAP(&g_moduleRefCount);
        if (!tap)
        {
            return E_OUTOFMEMORY;
        }

        const HRESULT hr = tap->QueryInterface(riid, ppvObject);
        tap->Release();
        return hr;
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) override
    {
        if (fLock)
        {
            g_moduleRefCount.fetch_add(1, std::memory_order_relaxed);
        }
        else
        {
            g_moduleRefCount.fetch_sub(1, std::memory_order_relaxed);
        }
        return S_OK;
    }

private:
    std::atomic<long> m_refCount{ 1 };
};

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ulReasonForCall, LPVOID /*lpReserved*/)
{
    if (ulReasonForCall == DLL_PROCESS_ATTACH)
    {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

_Use_decl_annotations_
STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv)
{
    if (!ppv)
    {
        return E_POINTER;
    }
    *ppv = nullptr;

    if (rclsid != shellix::CLSID_LiquidBarTAP)
    {
        return CLASS_E_CLASSNOTAVAILABLE;
    }

    auto* factory = new (std::nothrow) LiquidBarClassFactory();
    if (!factory)
    {
        return E_OUTOFMEMORY;
    }

    const HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

_Use_decl_annotations_
STDAPI DllCanUnloadNow()
{
    return (g_moduleRefCount.load(std::memory_order_acquire) == 0) ? S_OK : S_FALSE;
}
