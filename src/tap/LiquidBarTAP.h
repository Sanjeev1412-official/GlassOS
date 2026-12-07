#pragma once

#include <Windows.h>
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include <ocidl.h>
#include <xamlom.h>
#include <atomic>
#include <mutex>
#include <thread>

#include <winrt/Windows.System.h>

#include "Config.h"
#include "VisualTreeStyler.h"

namespace shellix
{

class LiquidBarTAP final
    : public IObjectWithSite
    , public IVisualTreeServiceCallback2
{
public:
    explicit LiquidBarTAP(std::atomic<long>* moduleRefCount);
    ~LiquidBarTAP();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IObjectWithSite
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* pUnkSite) override;
    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** ppvSite) override;

    // IVisualTreeServiceCallback
    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(
        ParentChildRelation relation,
        VisualElement element,
        VisualMutationType mutationType) override;

    // IVisualTreeServiceCallback2
    HRESULT STDMETHODCALLTYPE OnElementStateChanged(
        InstanceHandle element,
        VisualElementState elementState,
        LPCWSTR context) override;

private:
    void StartPipeServer();
    void StopPipeServer();
    void PipeServerLoop();
    void HandleIpcMessage(const IpcMessage& msg);

    std::atomic<long> m_refCount{ 1 };
    std::atomic<long>* m_moduleRefCount = nullptr;

    IUnknown* m_site = nullptr;
    IVisualTreeService3* m_visualTreeService = nullptr;
    IXamlDiagnostics* m_xamlDiagnostics = nullptr;

    std::mutex m_settingsMutex;
    LiquidBarSettings m_settings{};
    winrt::Windows::System::DispatcherQueue m_dispatcherQueue{ nullptr };
    VisualTreeStyler m_styler;

    HANDLE m_stopEvent = nullptr;
    std::thread m_pipeThread;
};

} // namespace shellix
