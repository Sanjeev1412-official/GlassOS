#include "LiquidBarTAP.h"

#include <cstring>
#include <cstdio>
#include <string>

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

namespace
{

void TapLog(const char* fmt, ...)
{
    wchar_t tempPath[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempPath);
    std::wstring logPath = std::wstring(tempPath) + L"SHELLIX_TAP.log";

    FILE* f = nullptr;
    if (_wfopen_s(&f, logPath.c_str(), L"a") == 0 && f)
    {
        va_list args;
        va_start(args, fmt);
        vfprintf(f, fmt, args);
        va_end(args);
        fprintf(f, "\n");
        fclose(f);
    }
}

bool IsExplorerProcess()
{
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    const wchar_t* slash = wcsrchr(path, L'\\');
    return _wcsicmp(slash ? slash + 1 : path, L"explorer.exe") == 0;
}

BOOL CALLBACK LogOwnWindow(HWND hwnd, LPARAM)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(hwnd))
    {
        char cls[128]{};
        GetClassNameA(hwnd, cls, ARRAYSIZE(cls));
        RECT rc{};
        GetWindowRect(hwnd, &rc);
        TapLog("Probe: window class=%s rect=%ld,%ld,%ld,%ld", cls, rc.left, rc.top, rc.right, rc.bottom);
    }
    return TRUE;
}

// Can this process capture the screen? Live refraction depends on it.
void ProbeCapture()
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIOutput> output;
    ComPtr<IDXGIOutput1> output1;
    ComPtr<IDXGIOutputDuplication> duplication;
    if (SUCCEEDED(hr)) hr = device.As(&dxgiDevice);
    if (SUCCEEDED(hr)) hr = dxgiDevice->GetAdapter(&adapter);
    if (SUCCEEDED(hr)) hr = adapter->EnumOutputs(0, &output);
    if (SUCCEEDED(hr)) hr = output.As(&output1);
    if (SUCCEEDED(hr)) hr = output1->DuplicateOutput(device.Get(), &duplication);
    TapLog("Probe: DuplicateOutput hr=0x%08X", hr);
}

} // namespace

namespace shellix
{

LiquidBarTAP::LiquidBarTAP(std::atomic<long>* moduleRefCount)
    : m_moduleRefCount(moduleRefCount)
{
    if (m_moduleRefCount)
    {
        m_moduleRefCount->fetch_add(1, std::memory_order_relaxed);
    }
}

LiquidBarTAP::~LiquidBarTAP()
{
    StopPipeServer();

    if (m_visualTreeService)
    {
        m_visualTreeService->UnadviseVisualTreeChange(this);
        m_visualTreeService->Release();
        m_visualTreeService = nullptr;
    }
    if (m_xamlDiagnostics)
    {
        m_xamlDiagnostics->Release();
        m_xamlDiagnostics = nullptr;
    }
    if (m_site)
    {
        m_site->Release();
        m_site = nullptr;
    }

    if (m_moduleRefCount)
    {
        m_moduleRefCount->fetch_sub(1, std::memory_order_relaxed);
    }
}

HRESULT STDMETHODCALLTYPE LiquidBarTAP::QueryInterface(REFIID riid, void** ppvObject)
{
    if (!ppvObject)
    {
        return E_POINTER;
    }
    *ppvObject = nullptr;

    if (riid == IID_IUnknown || riid == IID_IObjectWithSite)
    {
        *ppvObject = static_cast<IObjectWithSite*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == __uuidof(IVisualTreeServiceCallback) || riid == __uuidof(IVisualTreeServiceCallback2))
    {
        *ppvObject = static_cast<IVisualTreeServiceCallback2*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE LiquidBarTAP::AddRef()
{
    return static_cast<ULONG>(m_refCount.fetch_add(1, std::memory_order_relaxed) + 1);
}

ULONG STDMETHODCALLTYPE LiquidBarTAP::Release()
{
    const long count = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (count == 0)
    {
        delete this;
    }
    return static_cast<ULONG>(count);
}

HRESULT STDMETHODCALLTYPE LiquidBarTAP::SetSite(IUnknown* pUnkSite)
{
    if (m_site == pUnkSite)
    {
        return S_OK;
    }

    StopPipeServer();

    if (m_visualTreeService)
    {
        m_visualTreeService->UnadviseVisualTreeChange(this);
        m_visualTreeService->Release();
        m_visualTreeService = nullptr;
    }
    if (m_xamlDiagnostics)
    {
        m_xamlDiagnostics->Release();
        m_xamlDiagnostics = nullptr;
    }
    if (m_site)
    {
        m_site->Release();
        m_site = nullptr;
    }

    if (!pUnkSite)
    {
        if (m_dispatcherQueue)
        {
            m_dispatcherQueue.TryEnqueue([this]() {
                m_styler.Restore();
            });
        }
        return S_OK;
    }

    m_site = pUnkSite;
    m_site->AddRef();

    HRESULT hr = m_site->QueryInterface(IID_PPV_ARGS(&m_visualTreeService));
    if (FAILED(hr))
    {
        TapLog("SetSite: QueryInterface(IVisualTreeService3) failed hr=0x%08X", hr);
        return hr;
    }

    hr = m_site->QueryInterface(IID_PPV_ARGS(&m_xamlDiagnostics));
    if (FAILED(hr))
    {
        TapLog("SetSite: QueryInterface(IXamlDiagnostics) failed hr=0x%08X", hr);
        return hr;
    }

    if (!m_dispatcherQueue)
    {
        m_dispatcherQueue = winrt::Windows::System::DispatcherQueue::GetForCurrentThread();
    }
    TapLog("SetSite: attached! dispatcher=%p", m_dispatcherQueue ? (void*)winrt::get_abi(m_dispatcherQueue) : nullptr);

    // Only Explorer is styled and owns the pipe; other hosts are log-only for now
    if (IsExplorerProcess())
    {
        StartPipeServer();
    }

    hr = m_visualTreeService->AdviseVisualTreeChange(this);
    TapLog("SetSite: AdviseVisualTreeChange hr=0x%08X", hr);
    return hr;
}

HRESULT STDMETHODCALLTYPE LiquidBarTAP::GetSite(REFIID riid, void** ppvSite)
{
    if (!ppvSite)
    {
        return E_POINTER;
    }
    *ppvSite = nullptr;

    if (!m_site)
    {
        return E_FAIL;
    }
    return m_site->QueryInterface(riid, ppvSite);
}

HRESULT STDMETHODCALLTYPE LiquidBarTAP::OnVisualTreeChange(
    ParentChildRelation relation,
    VisualElement element,
    VisualMutationType mutationType)
{
    if (!m_dispatcherQueue)
    {
        m_dispatcherQueue = winrt::Windows::System::DispatcherQueue::GetForCurrentThread();
    }

    if (!m_xamlDiagnostics)
    {
        return S_OK;
    }

    static const bool isExplorer = IsExplorerProcess();
    if (!isExplorer)
    {
        if (mutationType == VisualMutationType::Add)
        {
            TapLog("Tree: handle=%llu parent=%llu type=%ls name=%ls",
                static_cast<unsigned long long>(element.Handle),
                static_cast<unsigned long long>(relation.Parent),
                element.Type ? element.Type : L"",
                element.Name ? element.Name : L"");

            if (element.Name && wcscmp(element.Name, L"ControlCenterRegion") == 0)
            {
                EnumWindows(LogOwnWindow, 0);
                ProbeCapture();
            }
        }
        return S_OK;
    }

    if (mutationType == VisualMutationType::Remove)
    {
        LiquidBarSettings snapshot;
        {
            std::lock_guard<std::mutex> lock(m_settingsMutex);
            snapshot = m_settings;
        }
        if (snapshot.enabled)
        {
            try { m_styler.OnElementRemoved(snapshot); } catch (...) {}
        }
        return S_OK;
    }

    if (mutationType != VisualMutationType::Add)
    {
        return S_OK;
    }

    IInspectable* inspectable = nullptr;
    if (SUCCEEDED(m_xamlDiagnostics->GetIInspectableFromHandle(element.Handle, &inspectable)) && inspectable)
    {
        LiquidBarSettings snapshot;
        {
            std::lock_guard<std::mutex> lock(m_settingsMutex);
            snapshot = m_settings;
        }
        try { m_styler.OnElementAdded(inspectable, element.Type, element.Name, snapshot); } catch (...) {}
        inspectable->Release();
    }

    return S_OK;
}

HRESULT STDMETHODCALLTYPE LiquidBarTAP::OnElementStateChanged(
    InstanceHandle /*element*/,
    VisualElementState /*elementState*/,
    LPCWSTR /*context*/)
{
    return S_OK;
}

void LiquidBarTAP::StartPipeServer()
{
    if (m_pipeThread.joinable())
    {
        return;
    }

    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_pipeThread = std::thread(&LiquidBarTAP::PipeServerLoop, this);
}

void LiquidBarTAP::StopPipeServer()
{
    if (m_stopEvent)
    {
        SetEvent(m_stopEvent);
    }
    if (m_pipeThread.joinable())
    {
        m_pipeThread.join();
    }
    if (m_stopEvent)
    {
        CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }
}

void LiquidBarTAP::PipeServerLoop()
{
    while (WaitForSingleObject(m_stopEvent, 0) == WAIT_TIMEOUT)
    {
        HANDLE hPipe = CreateNamedPipeW(
            PIPE_NAME,
            PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            0,
            sizeof(IpcMessage) * 4,
            0,
            nullptr);

        if (hPipe == INVALID_HANDLE_VALUE)
        {
            WaitForSingleObject(m_stopEvent, 250);
            continue;
        }

        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

        BOOL connected = ConnectNamedPipe(hPipe, &ov);
        if (!connected)
        {
            const DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING)
            {
                HANDLE waitHandles[2] = { m_stopEvent, ov.hEvent };
                const DWORD waitResult = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
                if (waitResult != WAIT_OBJECT_0 + 1)
                {
                    CancelIoEx(hPipe, &ov);
                    CloseHandle(ov.hEvent);
                    CloseHandle(hPipe);
                    break;
                }
                connected = TRUE;
            }
            else if (err == ERROR_PIPE_CONNECTED)
            {
                connected = TRUE;
            }
        }

        if (connected)
        {
            IpcMessage msg{};
            DWORD bytesRead = 0;
            OVERLAPPED readOv{};
            readOv.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

            BOOL readOk = ReadFile(hPipe, &msg, sizeof(msg), &bytesRead, &readOv);
            if (!readOk && GetLastError() == ERROR_IO_PENDING)
            {
                HANDLE readHandles[2] = { m_stopEvent, readOv.hEvent };
                if (WaitForMultipleObjects(2, readHandles, FALSE, 2000) == WAIT_OBJECT_0 + 1)
                {
                    readOk = GetOverlappedResult(hPipe, &readOv, &bytesRead, FALSE);
                }
                else
                {
                    CancelIoEx(hPipe, &readOv);
                }
            }
            CloseHandle(readOv.hEvent);

            if (readOk && bytesRead == sizeof(IpcMessage) &&
                msg.magic == IPC_MAGIC && msg.version == IPC_VERSION)
            {
                TapLog("Pipe: received cmd=%u enabled=%d centerDock=%d splitPills=%d",
                    static_cast<unsigned>(msg.command),
                    msg.settings.enabled ? 1 : 0,
                    msg.settings.centerDock ? 1 : 0,
                    msg.settings.splitPills ? 1 : 0);
                HandleIpcMessage(msg);
            }

            DisconnectNamedPipe(hPipe);
        }

        CloseHandle(ov.hEvent);
        CloseHandle(hPipe);
    }
}

void LiquidBarTAP::HandleIpcMessage(const IpcMessage& msg)
{
    {
        std::lock_guard<std::mutex> lock(m_settingsMutex);
        if (msg.command == IpcCommand::UpdateSettings)
        {
            m_settings = msg.settings;
        }
        else if (msg.command == IpcCommand::SetEnabled)
        {
            m_settings.enabled = msg.settings.enabled;
        }
        else if (msg.command == IpcCommand::Restore)
        {
            m_settings.enabled = false;
        }
    }

    if (!m_dispatcherQueue)
    {
        return;
    }

    // Keep this TAP instance alive while the UI thread processes the message
    AddRef();
    const bool enqueued = m_dispatcherQueue.TryEnqueue([this, msg]() {
        if (msg.command == IpcCommand::Restore)
        {
            m_styler.Restore();
        }
        else
        {
            LiquidBarSettings snapshot;
            {
                std::lock_guard<std::mutex> lock(m_settingsMutex);
                snapshot = m_settings;
            }
            if (snapshot.enabled)
            {
                m_styler.Apply(snapshot);
            }
            else
            {
                m_styler.Restore();
            }
        }
        Release();
    });

    if (!enqueued)
    {
        Release();
    }
}

} // namespace shellix
