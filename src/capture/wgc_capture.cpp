#include "wgc_capture.hpp"

#if defined(_WIN32)
#include <d3d11.h>
#include <dxgi1_2.h>
#include <roapi.h>
#include <winstring.h>
#include <wrl/client.h>
#include <windows.foundation.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cwchar>
#include <mutex>

namespace cppdesk {

// Windows 11 24H2 and later; MinGW has no header for it (ID and order are from Windows.Graphics.winmd). Not in the
// unnamed namespace: GCC sees no class there that implements it and drops the calls.
struct IGraphicsCaptureSession5 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_MinUpdateInterval(ABI::Windows::Foundation::TimeSpan* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_MinUpdateInterval(ABI::Windows::Foundation::TimeSpan value) = 0;
};
constexpr GUID kGraphicsCaptureSession5{ 0x67c0ea62, 0x1f85, 0x5061, { 0x92, 0x5a, 0x23, 0x9b, 0xe0, 0xac, 0x09, 0xcb } };

namespace {

using Microsoft::WRL::ComPtr;
namespace wgc = ABI::Windows::Graphics::Capture;
using ABI::Windows::Graphics::SizeInt32;
using ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;
using ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface;
using ::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess;
using FrameHandler = ABI::Windows::Foundation::ITypedEventHandler<wgc::Direct3D11CaptureFramePool*, IInspectable*>;

// Holds the newest picture only. Left in the pool, pictures get old while the loop is busy, and the privacy cloak would
// cover where a window is now, not where that picture shows it.
class NewestFrame final : public FrameHandler {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IAgileObject) && iid != __uuidof(FrameHandler)) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        *out = static_cast<FrameHandler*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --refs_;
        if (left == 0) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE Invoke(wgc::IDirect3D11CaptureFramePool* pool, IInspectable*) override {
        ComPtr<wgc::IDirect3D11CaptureFrame> frame, next;
        while (SUCCEEDED(pool->TryGetNextFrame(next.ReleaseAndGetAddressOf())) && next) frame = std::move(next);
        if (!frame) return S_OK;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            frame_ = frame;
        }
        arrived_.notify_one();
        return S_OK;
    }
    ComPtr<wgc::IDirect3D11CaptureFrame> take(std::chrono::milliseconds wait) {
        std::unique_lock<std::mutex> lock(mutex_);
        arrived_.wait_for(lock, wait, [this] { return frame_ != nullptr; });
        return std::move(frame_);
    }

private:
    std::atomic<ULONG> refs_{1};
    std::mutex mutex_;
    std::condition_variable arrived_;
    ComPtr<wgc::IDirect3D11CaptureFrame> frame_;
};

template <class T>
HRESULT activationFactory(const wchar_t* name, ComPtr<T>& out) {
    HSTRING_HEADER header;
    HSTRING text = nullptr;
    const HRESULT hr = WindowsCreateStringReference(name, static_cast<UINT32>(std::wcslen(name)), &header, &text);
    return FAILED(hr) ? hr : RoGetActivationFactory(text, __uuidof(T), reinterpret_cast<void**>(out.GetAddressOf()));
}

void closeObject(IUnknown* object) {
    ComPtr<ABI::Windows::Foundation::IClosable> closable;
    if (object && SUCCEEDED(object->QueryInterface(__uuidof(ABI::Windows::Foundation::IClosable), reinterpret_cast<void**>(closable.GetAddressOf())))) closable->Close();
}

} // namespace

struct WgcCapture::Impl {
    HMONITOR monitor = nullptr;
    SizeInt32 size{};
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> staging;
    ComPtr<wgc::IDirect3D11CaptureFramePool> pool;
    ComPtr<wgc::IGraphicsCaptureSession> session;
    ComPtr<NewestFrame> newest;
    EventRegistrationToken arrivedToken{};
    bool hasPicture = false;
    uint64_t startedTick = 0;

    ~Impl() {
        closeObject(session.Get());
        if (pool && newest) pool->remove_FrameArrived(arrivedToken);
        closeObject(pool.Get());
    }

    bool open(HMONITOR target) {
        if (!target) return false;   // Windows would take it for all of them
        monitor = target;
        // WinRT needs COM on the calling thread. This gives it to every thread that has none, for as long as the app runs.
        static const bool comReady = [] { CO_MTA_USAGE_COOKIE cookie; return SUCCEEDED(CoIncrementMTAUsage(&cookie)); }();
        if (!comReady) return false;

        ComPtr<IGraphicsCaptureItemInterop> items;
        ComPtr<wgc::IGraphicsCaptureItem> item;
        ComPtr<wgc::IDirect3D11CaptureFramePoolStatics2> pools;
        if (FAILED(activationFactory(L"Windows.Graphics.Capture.GraphicsCaptureItem", items)) ||
            FAILED(items->CreateForMonitor(monitor, __uuidof(wgc::IGraphicsCaptureItem), reinterpret_cast<void**>(item.GetAddressOf()))) ||
            FAILED(item->get_Size(&size)) || size.Width <= 0 || size.Height <= 0 ||
            FAILED(activationFactory(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool", pools))) return false;

        ComPtr<IDXGIDevice> dxgiDevice;
        ComPtr<IInspectable> inspectable;
        ComPtr<IDirect3DDevice> winrtDevice;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                     D3D11_SDK_VERSION, &device, nullptr, &context)) ||
            FAILED(device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(dxgiDevice.GetAddressOf()))) ||
            FAILED(CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.Get(), &inspectable)) ||
            FAILED(inspectable->QueryInterface(__uuidof(IDirect3DDevice), reinterpret_cast<void**>(winrtDevice.GetAddressOf())))) return false;

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(size.Width);
        desc.Height = static_cast<UINT>(size.Height);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return false;

        // One picture is held, one is being copied, one is free for Windows to fill
        if (FAILED(pools->CreateFreeThreaded(winrtDevice.Get(), ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized, 3, size, &pool)) ||
            FAILED(pool->CreateCaptureSession(item.Get(), &session))) return false;
        newest.Attach(new NewestFrame);
        if (FAILED(pool->add_FrameArrived(newest.Get(), &arrivedToken))) return false;

        // Windows 10 has the first from version 2004 on and the second not at all
        ComPtr<wgc::IGraphicsCaptureSession2> cursor;
        if (SUCCEEDED(session->QueryInterface(__uuidof(wgc::IGraphicsCaptureSession2), reinterpret_cast<void**>(cursor.GetAddressOf())))) cursor->put_IsCursorCaptureEnabled(false);
        ComPtr<wgc::IGraphicsCaptureSession3> border;
        if (SUCCEEDED(session->QueryInterface(__uuidof(wgc::IGraphicsCaptureSession3), reinterpret_cast<void**>(border.GetAddressOf())))) border->put_IsBorderRequired(false);
        // By default pictures are at least 16 ms apart, so an uneven 60 a second loses some. Pictures nobody takes are
        // dropped without being copied.
        ComPtr<IGraphicsCaptureSession5> interval;
        if (SUCCEEDED(session->QueryInterface(kGraphicsCaptureSession5, reinterpret_cast<void**>(interval.GetAddressOf())))) interval->put_MinUpdateInterval({ 40'000 });   // 4 ms, in 100 ns
        startedTick = GetTickCount64();
        return SUCCEEDED(session->StartCapture());
    }

    bool copy(wgc::IDirect3D11CaptureFrame* frame, std::vector<uint8_t>& bgra) {
        ComPtr<IDirect3DSurface> surface;
        ComPtr<IDirect3DDxgiInterfaceAccess> access;
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(frame->get_Surface(&surface)) ||
            FAILED(surface->QueryInterface(__uuidof(IDirect3DDxgiInterfaceAccess), reinterpret_cast<void**>(access.GetAddressOf()))) ||
            FAILED(access->GetInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(texture.GetAddressOf())))) return false;
        context->CopyResource(staging.Get(), texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
        const size_t rowBytes = static_cast<size_t>(size.Width) * 4;
        bgra.resize(rowBytes * size.Height);
        for (int r = 0; r < size.Height; ++r) {
            std::memcpy(bgra.data() + r * rowBytes, static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(r) * mapped.RowPitch, rowBytes);
        }
        context->Unmap(staging.Get(), 0);
        return true;
    }
};

WgcCapture::WgcCapture() = default;
WgcCapture::~WgcCapture() = default;

bool WgcCapture::start(HMONITOR monitor) {
    stop();
    auto impl = std::make_unique<Impl>();
    if (!impl->open(monitor)) return false;
    impl_ = std::move(impl);
    return true;
}

void WgcCapture::stop() { impl_.reset(); }

bool WgcCapture::running() const { return impl_ != nullptr; }

HMONITOR WgcCapture::monitor() const { return impl_ ? impl_->monitor : nullptr; }

void WgcCapture::withholdPicturesForTest() {
    impl_->pool->remove_FrameArrived(impl_->arrivedToken);
    impl_->newest->take(std::chrono::milliseconds(0));
}

bool WgcCapture::copyLatest(std::vector<uint8_t>& bgra, int& w, int& h, bool& isNew) {
    isNew = false;
    if (!impl_) return false;
    const auto frame = impl_->newest->take(std::chrono::milliseconds(10));
    if (!frame) {   // a still screen, or one that is gone
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(impl_->monitor, &info) || FAILED(impl_->device->GetDeviceRemovedReason()) ||
            (!impl_->hasPicture && GetTickCount64() - impl_->startedTick > 1000)) {
            stop();
            return false;
        }
        return impl_->hasPicture;
    }
    SizeInt32 size{};
    if (FAILED(frame->get_ContentSize(&size))) return impl_->hasPicture;
    if (size.Width != impl_->size.Width || size.Height != impl_->size.Height) {   // the resolution changed
        start(impl_->monitor);
        return false;
    }
    if (!impl_->copy(frame.Get(), bgra)) {
        stop();
        return false;
    }
    w = size.Width;
    h = size.Height;
    impl_->hasPicture = true;
    isNew = true;
    return true;
}

} // namespace cppdesk
#endif
