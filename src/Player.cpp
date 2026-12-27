#include "Player.h"
#include "Policy.h"
#include <d3d10.h>
#include <dxgi1_3.h>
#include <shlwapi.h>
#include <mferror.h>
#include <wincodec.h>
#include <cmath>
#include <new>
#include <thread>

namespace qj {
namespace {
struct DecodedImage {
    std::vector<BYTE> pixels;
    UINT nativeWidth{}, nativeHeight{};
    UINT decodedWidth{}, decodedHeight{};
};
DecodedImage DecodeImageFile(const fs::path& path, SIZE targetSize) {
    ComPtr<IWICImagingFactory> factory;
    Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
        L"初始化图片解码器失败");
    ComPtr<IWICBitmapDecoder> decoder;
    Check(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder),
        L"无法打开图片，请检查文件及 Windows 图片解码器");
    ComPtr<IWICBitmapFrameDecode> frame;
    Check(decoder->GetFrame(0, &frame), L"读取图片首帧失败");
    ComPtr<IWICBitmapSource> source = frame;
    ComPtr<IWICMetadataQueryReader> metadata;
    if (SUCCEEDED(frame->GetMetadataQueryReader(&metadata))) {
        PROPVARIANT orientation{};
        if ((SUCCEEDED(metadata->GetMetadataByName(L"/app1/ifd/{ushort=274}", &orientation)) ||
            SUCCEEDED(metadata->GetMetadataByName(L"/ifd/{ushort=274}", &orientation))) &&
            orientation.vt == VT_UI2 && orientation.uiVal >= 2 && orientation.uiVal <= 8) {
            // Apply the EXIF orientation before calculating the display size.
            constexpr WICBitmapTransformOptions transforms[] = {
                WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180, WICBitmapTransformFlipVertical,
                static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal),
                WICBitmapTransformRotate90,
                static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal),
                WICBitmapTransformRotate270
            };
            const auto transform = transforms[orientation.uiVal - 2];
            PropVariantClear(&orientation);
            ComPtr<IWICBitmapFlipRotator> rotated;
            Check(factory->CreateBitmapFlipRotator(&rotated), L"初始化图片方向失败");
            Check(rotated->Initialize(source.Get(), transform), L"调整图片方向失败");
            source = rotated;
        } else PropVariantClear(&orientation);
    }
    UINT nativeWidth{}, nativeHeight{};
    Check(source->GetSize(&nativeWidth, &nativeHeight), L"读取图片尺寸失败");
    constexpr UINT maxPixels = 64'000'000;
    if (!nativeWidth || !nativeHeight || nativeWidth > 32767 || nativeHeight > 32767 || nativeWidth > maxPixels / nativeHeight)
        throw Failure(L"图片尺寸无效或超过 6400 万像素", E_INVALIDARG);
    UINT decodeWidth = nativeWidth, decodeHeight = nativeHeight;
    if (targetSize.cx > 0 && targetSize.cy > 0) {
        if (nativeWidth > static_cast<UINT>(targetSize.cx) && nativeHeight > static_cast<UINT>(targetSize.cy)) {
            const double scale = std::max(static_cast<double>(targetSize.cx) / nativeWidth,
                static_cast<double>(targetSize.cy) / nativeHeight);
            if (scale < 1.0) {
                decodeWidth = std::clamp(static_cast<UINT>(std::lround(nativeWidth * scale)), 1U, nativeWidth);
                decodeHeight = std::clamp(static_cast<UINT>(std::lround(nativeHeight * scale)), 1U, nativeHeight);
            }
        } else {
            const UINT maxSingleAxis = static_cast<UINT>(std::max(targetSize.cx, targetSize.cy)) * 2U;
            const UINT longest = std::max(nativeWidth, nativeHeight);
            if (maxSingleAxis > 0 && longest > maxSingleAxis) {
                const double scale = static_cast<double>(maxSingleAxis) / longest;
                decodeWidth = std::clamp(static_cast<UINT>(std::lround(nativeWidth * scale)), 1U, nativeWidth);
                decodeHeight = std::clamp(static_cast<UINT>(std::lround(nativeHeight * scale)), 1U, nativeHeight);
            }
        }
    }
    if (decodeWidth < nativeWidth || decodeHeight < nativeHeight) {
        ComPtr<IWICBitmapScaler> scaler;
        Check(factory->CreateBitmapScaler(&scaler), L"初始化图片缩放器失败");
        Check(scaler->Initialize(source.Get(), decodeWidth, decodeHeight, WICBitmapInterpolationModeHighQualityCubic),
            L"缩放图片失败");
        source = scaler;
    }
    ComPtr<IWICFormatConverter> converter;
    Check(factory->CreateFormatConverter(&converter), L"初始化图片像素转换失败");
    Check(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
        nullptr, 0, WICBitmapPaletteTypeCustom), L"转换图片像素失败");
    const UINT stride = decodeWidth * 4;
    const UINT bytes = stride * decodeHeight;
    std::vector<BYTE> pixels(bytes);
    Check(converter->CopyPixels(nullptr, stride, bytes, pixels.data()), L"解码图片失败");
    return {std::move(pixels), nativeWidth, nativeHeight, decodeWidth, decodeHeight};
}
std::atomic<bool> g_mediaFoundationStarted{false};

ComPtr<IDXGIAdapter1> FindPrimaryMonitorAdapter() {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return {};
    const HMONITOR primary = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    if (!primary) return {};
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT adapterIndex = 0; factory->EnumAdapters1(adapterIndex, &adapter) != DXGI_ERROR_NOT_FOUND; ++adapterIndex) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
            ComPtr<IDXGIOutput> output;
            for (UINT outputIndex = 0; adapter->EnumOutputs(outputIndex, &output) != DXGI_ERROR_NOT_FOUND; ++outputIndex) {
                DXGI_OUTPUT_DESC outputDesc{};
                if (SUCCEEDED(output->GetDesc(&outputDesc)) && outputDesc.Monitor == primary)
                    return adapter;
                output.Reset();
            }
        }
        adapter.Reset();
    }
    return {};
}

class VideoOnlyMediaSource final : public IMFMediaSourceEx, public IMFGetService {
public:
    explicit VideoOnlyMediaSource(ComPtr<IMFMediaSource> inner) : inner_(std::move(inner)) {
        if (inner_) {
            inner_.As(&innerEx_);
            inner_.As(&innerService_);
        }
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFMediaEventGenerator) || iid == __uuidof(IMFMediaSource)) {
            *object = static_cast<IMFMediaSource*>(this);
            AddRef();
            return S_OK;
        }
        if (iid == __uuidof(IMFMediaSourceEx) && innerEx_) {
            *object = static_cast<IMFMediaSourceEx*>(this);
            AddRef();
            return S_OK;
        }
        if (iid == __uuidof(IMFGetService) && innerService_) {
            *object = static_cast<IMFGetService*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG count = --references_;
        if (!count) delete this;
        return count;
    }

    // IMFMediaEventGenerator
    HRESULT STDMETHODCALLTYPE GetEvent(DWORD dwFlags, IMFMediaEvent** ppEvent) override {
        return inner_->GetEvent(dwFlags, ppEvent);
    }
    HRESULT STDMETHODCALLTYPE BeginGetEvent(IMFAsyncCallback* pCallback, IUnknown* punkState) override {
        return inner_->BeginGetEvent(pCallback, punkState);
    }
    HRESULT STDMETHODCALLTYPE EndGetEvent(IMFAsyncResult* pResult, IMFMediaEvent** ppEvent) override {
        return inner_->EndGetEvent(pResult, ppEvent);
    }
    HRESULT STDMETHODCALLTYPE QueueEvent(MediaEventType met, REFGUID guidExtendedType, HRESULT hrStatus,
        const PROPVARIANT* pvValue) override {
        return inner_->QueueEvent(met, guidExtendedType, hrStatus, pvValue);
    }

    // IMFMediaSource
    HRESULT STDMETHODCALLTYPE GetCharacteristics(DWORD* pdwCharacteristics) override {
        return inner_->GetCharacteristics(pdwCharacteristics);
    }
    HRESULT STDMETHODCALLTYPE CreatePresentationDescriptor(IMFPresentationDescriptor** ppPresentationDescriptor) override {
        if (!ppPresentationDescriptor) return E_POINTER;
        *ppPresentationDescriptor = nullptr;
        ComPtr<IMFPresentationDescriptor> original;
        HRESULT hr = inner_->CreatePresentationDescriptor(&original);
        if (FAILED(hr) || !original) return hr;
        DWORD count{};
        hr = original->GetStreamDescriptorCount(&count);
        if (FAILED(hr)) return hr;

        std::vector<ComPtr<IMFStreamDescriptor>> keptDescriptors;
        std::vector<BOOL> keptSelection;
        keptDescriptors.reserve(count);
        keptSelection.reserve(count);
        bool removedAudio = false;
        for (DWORD i = 0; i < count; ++i) {
            BOOL selected{};
            ComPtr<IMFStreamDescriptor> descriptor;
            hr = original->GetStreamDescriptorByIndex(i, &selected, &descriptor);
            if (FAILED(hr) || !descriptor) return FAILED(hr) ? hr : E_FAIL;
            if (IsAudioStream(descriptor.Get())) {
                removedAudio = true;
                continue;
            }
            keptDescriptors.push_back(std::move(descriptor));
            keptSelection.push_back(selected);
        }
        if (!removedAudio) {
            *ppPresentationDescriptor = original.Detach();
            return S_OK;
        }
        if (keptDescriptors.empty()) return MF_E_INVALIDMEDIATYPE;

        std::vector<IMFStreamDescriptor*> rawDescriptors;
        rawDescriptors.reserve(keptDescriptors.size());
        for (const auto& descriptor : keptDescriptors) rawDescriptors.push_back(descriptor.Get());
        ComPtr<IMFPresentationDescriptor> filtered;
        hr = MFCreatePresentationDescriptor(static_cast<DWORD>(rawDescriptors.size()), rawDescriptors.data(), &filtered);
        if (FAILED(hr)) return hr;
        original->CopyAllItems(filtered.Get());
        for (DWORD i = 0; i < static_cast<DWORD>(keptSelection.size()); ++i) {
            hr = keptSelection[i] ? filtered->SelectStream(i) : filtered->DeselectStream(i);
            if (FAILED(hr)) return hr;
        }
        *ppPresentationDescriptor = filtered.Detach();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Start(IMFPresentationDescriptor* pPresentationDescriptor,
        const GUID* pguidTimeFormat, const PROPVARIANT* pvarStartPosition) override {
        if (!pPresentationDescriptor) return inner_->Start(nullptr, pguidTimeFormat, pvarStartPosition);
        DWORD requestedCount{};
        HRESULT hr = pPresentationDescriptor->GetStreamDescriptorCount(&requestedCount);
        if (FAILED(hr)) return hr;
        std::vector<DWORD> selectedIds;
        selectedIds.reserve(requestedCount);
        for (DWORD i = 0; i < requestedCount; ++i) {
            BOOL selected{};
            ComPtr<IMFStreamDescriptor> descriptor;
            if (SUCCEEDED(pPresentationDescriptor->GetStreamDescriptorByIndex(i, &selected, &descriptor)) &&
                descriptor && selected && !IsAudioStream(descriptor.Get())) {
                DWORD streamId{};
                if (SUCCEEDED(descriptor->GetStreamIdentifier(&streamId))) selectedIds.push_back(streamId);
            }
        }
        ComPtr<IMFPresentationDescriptor> innerDescriptor;
        hr = inner_->CreatePresentationDescriptor(&innerDescriptor);
        if (FAILED(hr) || !innerDescriptor) return FAILED(hr) ? hr : E_FAIL;
        DWORD innerCount{};
        hr = innerDescriptor->GetStreamDescriptorCount(&innerCount);
        if (FAILED(hr)) return hr;
        for (DWORD i = 0; i < innerCount; ++i) {
            BOOL wasSelected{};
            ComPtr<IMFStreamDescriptor> descriptor;
            if (FAILED(innerDescriptor->GetStreamDescriptorByIndex(i, &wasSelected, &descriptor)) || !descriptor) continue;
            innerDescriptor->DeselectStream(i);
            if (IsAudioStream(descriptor.Get())) continue;
            DWORD streamId{};
            if (SUCCEEDED(descriptor->GetStreamIdentifier(&streamId)) &&
                std::find(selectedIds.begin(), selectedIds.end(), streamId) != selectedIds.end()) {
                innerDescriptor->SelectStream(i);
            }
        }
        return inner_->Start(innerDescriptor.Get(), pguidTimeFormat, pvarStartPosition);
    }
    HRESULT STDMETHODCALLTYPE Stop() override { return inner_->Stop(); }
    HRESULT STDMETHODCALLTYPE Pause() override { return inner_->Pause(); }
    HRESULT STDMETHODCALLTYPE Shutdown() override { return inner_->Shutdown(); }

    // IMFMediaSourceEx
    HRESULT STDMETHODCALLTYPE GetSourceAttributes(IMFAttributes** ppAttributes) override {
        return innerEx_ ? innerEx_->GetSourceAttributes(ppAttributes) : E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetStreamAttributes(DWORD dwStreamIdentifier, IMFAttributes** ppAttributes) override {
        return innerEx_ ? innerEx_->GetStreamAttributes(dwStreamIdentifier, ppAttributes) : E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetD3DManager(IUnknown* pManager) override {
        return innerEx_ ? innerEx_->SetD3DManager(pManager) : E_NOTIMPL;
    }

    // IMFGetService
    HRESULT STDMETHODCALLTYPE GetService(REFGUID guidService, REFIID riid, LPVOID* ppvObject) override {
        return innerService_ ? innerService_->GetService(guidService, riid, ppvObject) : MF_E_UNSUPPORTED_SERVICE;
    }

private:
    static bool IsAudioStream(IMFStreamDescriptor* descriptor) {
        if (!descriptor) return false;
        ComPtr<IMFMediaTypeHandler> handler;
        if (FAILED(descriptor->GetMediaTypeHandler(&handler)) || !handler) return false;
        GUID majorType{};
        return SUCCEEDED(handler->GetMajorType(&majorType)) && majorType == MFMediaType_Audio;
    }

    std::atomic<ULONG> references_{1};
    ComPtr<IMFMediaSource> inner_;
    ComPtr<IMFMediaSourceEx> innerEx_;
    ComPtr<IMFGetService> innerService_;
};

class __declspec(uuid("7B8F6F0D-5C8C-4D7E-A74F-B5F1C80E3E41")) VideoOnlyCancelCookie final : public IUnknown {
public:
    VideoOnlyCancelCookie(ComPtr<IMFSourceResolver> resolver, ComPtr<IUnknown> innerCookie)
        : resolver_(std::move(resolver)), innerCookie_(std::move(innerCookie)) {}
    HRESULT Cancel() {
        return resolver_ && innerCookie_ ? resolver_->CancelObjectCreation(innerCookie_.Get()) : S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(VideoOnlyCancelCookie)) {
            *object = this;
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG count = --references_;
        if (!count) delete this;
        return count;
    }
private:
    std::atomic<ULONG> references_{1};
    ComPtr<IMFSourceResolver> resolver_;
    ComPtr<IUnknown> innerCookie_;
};

class VideoOnlyMediaEngineExtension final : public IMFMediaEngineExtension {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFMediaEngineExtension)) {
            *object = static_cast<IMFMediaEngineExtension*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG count = --references_;
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE CanPlayType(BOOL, BSTR, MF_MEDIA_ENGINE_CANPLAY* pAnswer) override {
        if (!pAnswer) return E_POINTER;
        *pAnswer = MF_MEDIA_ENGINE_CANPLAY_NOT_SUPPORTED;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE BeginCreateObject(BSTR bstrURL, IMFByteStream* pByteStream, MF_OBJECT_TYPE type,
        IUnknown** ppIUnknownCancelCookie, IMFAsyncCallback* pCallback, IUnknown* punkState) override {
        if (ppIUnknownCancelCookie) *ppIUnknownCancelCookie = nullptr;
        if (!pCallback) return E_POINTER;
        if (type != MF_OBJECT_MEDIASOURCE) return MF_E_UNSUPPORTED_BYTESTREAM_TYPE;
        if (!pByteStream && (!bstrURL || !*bstrURL)) return E_INVALIDARG;

        ComPtr<IMFSourceResolver> resolver;
        HRESULT hr = MFCreateSourceResolver(&resolver);
        if (FAILED(hr)) return hr;

        ComPtr<ResolveCallback> callback;
        callback.Attach(new (std::nothrow) ResolveCallback(resolver, pByteStream != nullptr, pCallback, punkState));
        if (!callback) return E_OUTOFMEMORY;

        ComPtr<IUnknown> innerCookie;
        constexpr DWORD flags = MF_RESOLUTION_MEDIASOURCE |
            MF_RESOLUTION_CONTENT_DOES_NOT_HAVE_TO_MATCH_EXTENSION_OR_MIME_TYPE | MF_RESOLUTION_READ;
        if (pByteStream) {
            hr = resolver->BeginCreateObjectFromByteStream(pByteStream, bstrURL, flags, nullptr,
                &innerCookie, callback.Get(), nullptr);
        } else {
            hr = resolver->BeginCreateObjectFromURL(bstrURL, flags, nullptr,
                &innerCookie, callback.Get(), nullptr);
        }
        if (FAILED(hr)) return hr;
        if (ppIUnknownCancelCookie && innerCookie) {
            auto* cookie = new (std::nothrow) VideoOnlyCancelCookie(std::move(resolver), std::move(innerCookie));
            if (!cookie) return E_OUTOFMEMORY;
            *ppIUnknownCancelCookie = cookie;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CancelObjectCreation(IUnknown* pIUnknownCancelCookie) override {
        if (!pIUnknownCancelCookie) return S_OK;
        ComPtr<VideoOnlyCancelCookie> cookie;
        if (SUCCEEDED(pIUnknownCancelCookie->QueryInterface(__uuidof(VideoOnlyCancelCookie),
            reinterpret_cast<void**>(cookie.GetAddressOf()))) && cookie) {
            return cookie->Cancel();
        }
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE EndCreateObject(IMFAsyncResult* pResult, IUnknown** ppObject) override {
        if (!pResult || !ppObject) return E_POINTER;
        *ppObject = nullptr;
        const HRESULT status = pResult->GetStatus();
        if (FAILED(status)) return status;
        return pResult->GetObject(ppObject);
    }

private:
    class ResolveCallback final : public IMFAsyncCallback {
    public:
        ResolveCallback(ComPtr<IMFSourceResolver> resolver, bool fromByteStream,
            IMFAsyncCallback* outerCallback, IUnknown* outerState)
            : resolver_(std::move(resolver)), fromByteStream_(fromByteStream),
              outerCallback_(outerCallback), outerState_(outerState) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
            if (!object) return E_POINTER;
            *object = nullptr;
            if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFAsyncCallback)) {
                *object = static_cast<IMFAsyncCallback*>(this);
                AddRef();
                return S_OK;
            }
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
        ULONG STDMETHODCALLTYPE Release() override {
            const ULONG count = --references_;
            if (!count) delete this;
            return count;
        }
        HRESULT STDMETHODCALLTYPE GetParameters(DWORD*, DWORD*) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE Invoke(IMFAsyncResult* pAsyncResult) override {
            MF_OBJECT_TYPE resolvedType = MF_OBJECT_INVALID;
            ComPtr<IUnknown> object;
            HRESULT hr = fromByteStream_
                ? resolver_->EndCreateObjectFromByteStream(pAsyncResult, &resolvedType, &object)
                : resolver_->EndCreateObjectFromURL(pAsyncResult, &resolvedType, &object);
            ComPtr<IUnknown> resultObject;
            if (SUCCEEDED(hr) && object) {
                if (resolvedType != MF_OBJECT_MEDIASOURCE) {
                    hr = MF_E_UNSUPPORTED_BYTESTREAM_TYPE;
                } else {
                    ComPtr<IMFMediaSource> source;
                    hr = object.As(&source);
                    if (SUCCEEDED(hr) && source) {
                        auto* wrapped = new (std::nothrow) VideoOnlyMediaSource(std::move(source));
                        if (!wrapped) hr = E_OUTOFMEMORY;
                        else resultObject.Attach(static_cast<IMFMediaSource*>(wrapped));
                    }
                }
            }
            ComPtr<IMFAsyncResult> outerResult;
            if (SUCCEEDED(MFCreateAsyncResult(resultObject.Get(), outerCallback_.Get(), outerState_.Get(), &outerResult))) {
                outerResult->SetStatus(hr);
                MFInvokeCallback(outerResult.Get());
            }
            return S_OK;
        }
    private:
        std::atomic<ULONG> references_{1};
        ComPtr<IMFSourceResolver> resolver_;
        bool fromByteStream_;
        ComPtr<IMFAsyncCallback> outerCallback_;
        ComPtr<IUnknown> outerState_;
    };

    std::atomic<ULONG> references_{1};
};
} // namespace

void EnsureMediaFoundation() {
    if (g_mediaFoundationStarted.load(std::memory_order_acquire)) return;
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(hr)) hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    Check(hr, L"初始化 Windows 媒体组件失败（Windows N 需要媒体功能包）");
    g_mediaFoundationStarted.store(true, std::memory_order_release);
}

void ShutdownMediaFoundation() {
    if (g_mediaFoundationStarted.exchange(false, std::memory_order_acq_rel)) MFShutdown();
}

class MediaNotify final : public IMFMediaEngineNotify {
public:
    MediaNotify(HWND window, UINT generation) : window_(window), generation_(generation) {}
    void Detach() { window_.store(nullptr); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFMediaEngineNotify)) {
            *object = static_cast<IMFMediaEngineNotify*>(this); AddRef(); return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG count = --references_;
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE EventNotify(DWORD code, DWORD_PTR first, DWORD second) override {
        if (code == MF_MEDIA_ENGINE_EVENT_NOTIFYSTABLESTATE) { SetEvent(reinterpret_cast<HANDLE>(first)); return S_OK; }
        if (code == MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA || code == MF_MEDIA_ENGINE_EVENT_ERROR ||
            code == MF_MEDIA_ENGINE_EVENT_PLAYING || code == MF_MEDIA_ENGINE_EVENT_FRAMESTEPCOMPLETED ||
            code == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY ||
            code == MF_MEDIA_ENGINE_EVENT_RESOURCELOST ||
            code == MF_MEDIA_ENGINE_EVENT_STREAMRENDERINGERROR) {
            if (HWND window = window_.load()) {
                const auto packed = (static_cast<UINT64>(second) << 32) | code;
                PostMessageW(window, MsgMedia, generation_, static_cast<LPARAM>(packed));
            }
        }
        return S_OK;
    }
private:
    std::atomic<ULONG> references_{1};
    std::atomic<HWND> window_;
    UINT generation_;
};

Player::Player() = default;
Player::~Player() { Close(); }

void Player::ShareGraphicsFrom(const Player& other) {
    if (!other.device_ || !other.composition_ || FAILED(other.device_->GetDeviceRemovedReason())) return;
    device_ = other.device_;
    composition_ = other.composition_;
    adapterName_ = other.adapterName_;
    adapterLuid_ = other.adapterLuid_;
    hasAdapterLuid_ = other.hasAdapterLuid_;
}

bool Player::MatchesPrimaryAdapter() const {
    if (IsImage() || !hasAdapterLuid_ || !device_) return true;
    const auto primary = FindPrimaryMonitorAdapter();
    if (!primary) return true;
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(primary->GetDesc1(&desc))) return true;
    return desc.AdapterLuid.LowPart == adapterLuid_.LowPart &&
        desc.AdapterLuid.HighPart == adapterLuid_.HighPart;
}

SIZE Player::TargetOutputSize() const {
    RECT client{};
    if (window_ && GetClientRect(window_, &client) && client.right > client.left && client.bottom > client.top)
        return {client.right - client.left, client.bottom - client.top};
    MONITORINFO monitor{sizeof(monitor)};
    if (GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor))
        return {monitor.rcMonitor.right - monitor.rcMonitor.left, monitor.rcMonitor.bottom - monitor.rcMonitor.top};
    return {};
}

void Player::Open(HWND window, HWND controller, UINT generation, const fs::path& path, bool muted, FitMode fit,
    int volume, bool temporarilyMuted, double startTime, int speed) {
    ComPtr<ID3D11Device> sharedDevice = std::move(device_);
    ComPtr<IDCompositionDevice> sharedComposition = std::move(composition_);
    std::wstring sharedAdapter = std::move(adapterName_);
    const LUID sharedAdapterLuid = adapterLuid_;
    const bool sharedHasAdapterLuid = hasAdapterLuid_;
    Close();
    window_ = window;
    fit_ = fit;
    volume_ = std::clamp(volume, 0, 100);
    speed_ = std::clamp(speed, MinPlaybackSpeed, MaxPlaybackSpeed);
    const bool wantAudioModule = !muted && volume_ > 0;
    audioPipelineActive_ = wantAudioModule;
    muted_ = muted || temporarilyMuted;
    startTime_ = startTime > 0.05 ? startTime : 0.0;

    if (qj::IsImage(path)) {
        sharedComposition.Reset();
        sharedDevice.Reset();
        isImagePath_ = true;
        imagePath_ = path;
        const auto targetSize = TargetOutputSize();
        if (!controller) {
            try { OpenImage(path, targetSize); }
            catch (const std::bad_alloc&) { throw Failure(L"图片解码所需内存不足", E_OUTOFMEMORY); }
            Resize();
            return;
        }
        auto state = std::make_shared<ImageDecodeState>();
        imageDecode_ = state;
        std::thread([state, controller, generation, path, targetSize]() {
            const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const bool comInitialized = SUCCEEDED(init);
            try {
                if (FAILED(init) && init != RPC_E_CHANGED_MODE)
                    throw Failure(L"初始化图片解码组件失败", init);
                auto decoded = DecodeImageFile(path, targetSize);
                if (!state->canceled.load()) {
                    std::lock_guard guard(state->lock);
                    state->pixels = std::move(decoded.pixels);
                    state->width = decoded.nativeWidth;
                    state->height = decoded.nativeHeight;
                    state->decodedWidth = decoded.decodedWidth;
                    state->decodedHeight = decoded.decodedHeight;
                }
            } catch (const Failure& error) {
                std::lock_guard guard(state->lock);
                state->error = error;
            } catch (const std::bad_alloc&) {
                std::lock_guard guard(state->lock);
                state->error = Failure(L"图片解码所需内存不足", E_OUTOFMEMORY);
            } catch (const std::exception&) {
                std::lock_guard guard(state->lock);
                state->error = Failure(L"解码图片失败", E_FAIL);
            }
            if (comInitialized) CoUninitialize();
            if (!state->canceled.load())
                PostMessageW(controller, MsgImageReady, generation, 0);
        }).detach();
        return;
    }

    EnsureMediaFoundation();

    if (sharedDevice && sharedComposition && SUCCEEDED(sharedDevice->GetDeviceRemovedReason())) {
        device_ = std::move(sharedDevice);
        composition_ = std::move(sharedComposition);
        adapterName_ = std::move(sharedAdapter);
        adapterLuid_ = sharedAdapterLuid;
        hasAdapterLuid_ = sharedHasAdapterLuid;
    } else {
        sharedComposition.Reset();
        sharedDevice.Reset();
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        constexpr UINT deviceFlags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        const auto primaryAdapter = FindPrimaryMonitorAdapter();
        HRESULT deviceHr = E_FAIL;
        if (primaryAdapter) {
            deviceHr = D3D11CreateDevice(primaryAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                deviceFlags, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &device_, nullptr, nullptr);
        }
        if (FAILED(deviceHr)) {
            Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                deviceFlags, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &device_, nullptr, nullptr),
                L"创建 Direct3D 11 硬件设备失败");
        }
        ComPtr<ID3D10Multithread> multi;
        Check(device_.As(&multi), L"初始化视频线程保护失败");
        multi->SetMultithreadProtected(TRUE);
        ComPtr<IDXGIDevice> dxgi;
        Check(device_.As(&dxgi), L"初始化 DXGI 设备失败");
        ComPtr<IDXGIAdapter> adapter;
        Check(dxgi->GetAdapter(&adapter), L"读取显卡失败");
        DXGI_ADAPTER_DESC description{};
        Check(adapter->GetDesc(&description), L"读取显卡信息失败");
        adapterName_ = description.Description;
        adapterLuid_ = description.AdapterLuid;
        hasAdapterLuid_ = true;
        Check(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&composition_)), L"创建桌面合成设备失败");
    }

    UINT token{};
    Check(MFCreateDXGIDeviceManager(&token, &manager_), L"初始化视频设备管理器失败");
    Check(manager_->ResetDevice(device_.Get(), token), L"连接视频硬件设备失败");
    Check(composition_->CreateTargetForHwnd(window, TRUE, &target_), L"创建视频合成目标失败");
    Check(composition_->CreateVisual(&visual_), L"创建视频画面失败");
    visual_->SetBitmapInterpolationMode(DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR);
    visual_->SetBorderMode(DCOMPOSITION_BORDER_MODE_HARD);
    Check(target_->SetRoot(visual_.Get()), L"设置视频合成目标失败");

    ComPtr<IMFMediaEngineClassFactory> factory;
    Check(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&factory)), L"创建 Windows 视频引擎失败");

    ComPtr<IMFMediaEngineExtension> videoOnlyExtension;
    if (!wantAudioModule) {
        auto* extension = new (std::nothrow) VideoOnlyMediaEngineExtension();
        if (!extension) throw Failure(L"初始化静音视频扩展失败", E_OUTOFMEMORY);
        videoOnlyExtension.Attach(extension);
    }

    notify_.Attach(new MediaNotify(controller, generation));
    const DWORD createFlags = wantAudioModule ? 0UL : static_cast<DWORD>(MF_MEDIA_ENGINE_FORCEMUTE);
    constexpr DXGI_FORMAT outputFormats[] = {DXGI_FORMAT_NV12, DXGI_FORMAT_B8G8R8A8_UNORM};
    HRESULT createHr = E_FAIL;
    for (const DXGI_FORMAT format : outputFormats) {
        ComPtr<IMFAttributes> attributes;
        Check(MFCreateAttributes(&attributes, wantAudioModule ? 3U : 4U), L"创建播放器参数失败");
        Check(attributes->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify_.Get()), L"设置视频回调失败");
        Check(attributes->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, manager_.Get()), L"设置硬件视频设备失败");
        Check(attributes->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, format), L"设置视频格式失败");
        if (videoOnlyExtension)
            Check(attributes->SetUnknown(MF_MEDIA_ENGINE_EXTENSION, videoOnlyExtension.Get()), L"设置静音视频扩展失败");
        createHr = factory->CreateInstance(createFlags, attributes.Get(), &engine_);
        if (SUCCEEDED(createHr)) {
            usingNv12_ = (format == DXGI_FORMAT_NV12);
            break;
        }
        engine_.Reset();
    }
    Check(createHr, L"创建视频播放器失败");
    Check(engine_.As(&extended_), L"初始化视频扩展接口失败");
    if (wantAudioModule) {
        Check(engine_->SetVolume(static_cast<double>(volume_) / 100.0), L"设置音量失败");
        Check(engine_->SetMuted(temporarilyMuted ? TRUE : FALSE), L"设置静音失败");
    } else {
        Check(engine_->SetVolume(0.0), L"设置音量失败");
        Check(engine_->SetMuted(TRUE), L"设置静音失败");
    }
    Check(engine_->SetLoop(TRUE), L"设置循环播放失败");
    Check(engine_->SetAutoPlay(FALSE), L"设置播放行为失败");

    wchar_t stackUrl[MAX_PATH + 32]{};
    DWORD stackLength = ARRAYSIZE(stackUrl);
    std::wstring heapUrl;
    const wchar_t* urlPointer = stackUrl;
    HRESULT urlHr = UrlCreateFromPathW(path.c_str(), stackUrl, &stackLength, 0);
    if (urlHr == E_POINTER) {
        heapUrl.resize(32768, L'\0');
        DWORD heapLength = static_cast<DWORD>(heapUrl.size());
        urlHr = UrlCreateFromPathW(path.c_str(), heapUrl.data(), &heapLength, 0);
        urlPointer = heapUrl.c_str();
    }
    Check(urlHr, L"读取视频路径失败");
    BSTR source = SysAllocString(urlPointer);
    if (!source) throw Failure(L"分配视频路径失败", E_OUTOFMEMORY);
    const HRESULT hr = engine_->SetSource(source);
    SysFreeString(source);
    Check(hr, L"打开视频失败");
}

void Player::OpenImage(const fs::path& path, SIZE targetSize) {
    auto decoded = DecodeImageFile(path, targetSize);
    InvalidateImageCache();
    imagePixels_ = std::move(decoded.pixels);
    imagePath_ = path;
    isImagePath_ = true;
    width_ = decoded.nativeWidth;
    height_ = decoded.nativeHeight;
    decodedWidth_ = decoded.decodedWidth;
    decodedHeight_ = decoded.decodedHeight;
    ready_ = true;
}

void Player::FinishImageDecode() {
    auto state = std::move(imageDecode_);
    if (!state) return;
    std::lock_guard guard(state->lock);
    if (state->error) throw *state->error;
    InvalidateImageCache();
    imagePixels_ = std::move(state->pixels);
    width_ = state->width;
    height_ = state->height;
    decodedWidth_ = state->decodedWidth;
    decodedHeight_ = state->decodedHeight;
    ready_ = !imagePixels_.empty();
    Resize();
}

void Player::InvalidateImageCache() const {
    if (cachedBitmap_) {
        DeleteObject(cachedBitmap_);
        cachedBitmap_ = nullptr;
    }
    cachedWidth_ = cachedHeight_ = 0;
}

void Player::RenderImageToDc(HDC dc, RECT destination) const {
    const LONG w = destination.right - destination.left;
    const LONG h = destination.bottom - destination.top;
    if (imagePixels_.empty() || !decodedWidth_ || !decodedHeight_ || w <= 0 || h <= 0) return;
    int x{}, y{}, sourceW = static_cast<int>(decodedWidth_), sourceH = static_cast<int>(decodedHeight_);
    if (fit_ == FitMode::Fill) {
        const auto crop = FillCrop(decodedWidth_, decodedHeight_, static_cast<UINT>(w), static_cast<UINT>(h));
        x = static_cast<int>(crop.left * static_cast<float>(decodedWidth_));
        y = static_cast<int>(crop.top * static_cast<float>(decodedHeight_));
        sourceW = std::max(1, static_cast<int>(crop.right * static_cast<float>(decodedWidth_)) - x);
        sourceH = std::max(1, static_cast<int>(crop.bottom * static_cast<float>(decodedHeight_)) - y);
    } else if (fit_ == FitMode::Fit) {
        FillRect(dc, &destination, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        const double scale = std::min(static_cast<double>(w) / decodedWidth_, static_cast<double>(h) / decodedHeight_);
        const LONG drawW = std::max(1L, static_cast<LONG>(decodedWidth_ * scale));
        const LONG drawH = std::max(1L, static_cast<LONG>(decodedHeight_ * scale));
        destination.left += (w - drawW) / 2;
        destination.top += (h - drawH) / 2;
        destination.right = destination.left + drawW;
        destination.bottom = destination.top + drawH;
    }
    const LONG destW = destination.right - destination.left;
    const LONG destH = destination.bottom - destination.top;
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = static_cast<LONG>(decodedWidth_);
    bitmap.bmiHeader.biHeight = -static_cast<LONG>(decodedHeight_);
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    SetStretchBltMode(dc, sourceW == destW && sourceH == destH ? COLORONCOLOR : HALFTONE);
    if (sourceW != destW || sourceH != destH) SetBrushOrgEx(dc, 0, 0, nullptr);
    StretchDIBits(dc, destination.left, destination.top, destW, destH,
        x, y, sourceW, sourceH, imagePixels_.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY);
}

void Player::PaintImage(HDC dc, RECT destination, const RECT* clip) const {
    const LONG w = destination.right - destination.left;
    const LONG h = destination.bottom - destination.top;
    if (imagePixels_.empty() || !decodedWidth_ || !decodedHeight_ || w <= 0 || h <= 0) return;

    RECT target = destination;
    if (clip && !IntersectRect(&target, &destination, clip)) return;

    if (!cachedBitmap_ || cachedWidth_ != w || cachedHeight_ != h || cachedFit_ != fit_) {
        InvalidateImageCache();
        HDC memDc = CreateCompatibleDC(dc);
        HBITMAP bitmap = memDc ? CreateCompatibleBitmap(dc, w, h) : nullptr;
        if (memDc && bitmap) {
            const HGDIOBJ previous = SelectObject(memDc, bitmap);
            RenderImageToDc(memDc, RECT{0, 0, w, h});
            SelectObject(memDc, previous);
            cachedBitmap_ = bitmap;
            cachedWidth_ = w;
            cachedHeight_ = h;
            cachedFit_ = fit_;
        } else {
            if (bitmap) DeleteObject(bitmap);
        }
        if (memDc) DeleteDC(memDc);
    }

    if (cachedBitmap_) {
        if (HDC memDc = CreateCompatibleDC(dc)) {
            const HGDIOBJ previous = SelectObject(memDc, cachedBitmap_);
            BitBlt(dc, target.left, target.top, target.right - target.left, target.bottom - target.top,
                memDc, target.left - destination.left, target.top - destination.top, SRCCOPY);
            SelectObject(memDc, previous);
            DeleteDC(memDc);
            return;
        }
    }
    RenderImageToDc(dc, destination);
}

void Player::Ready() {
    if (ready_) return;
    Check(engine_->GetNativeVideoSize(&width_, &height_), L"读取视频尺寸失败");
    if (!width_ || !height_) throw Failure(L"文件没有可播放的视频画面", MF_E_INVALIDMEDIATYPE);
    Check(extended_->EnableWindowlessSwapchainMode(TRUE), L"启用视频交换链失败");
    Resize();
    Check(extended_->GetVideoSwapchainHandle(&surfaceHandle_), L"读取视频交换链失败");
    Check(composition_->CreateSurfaceFromHandle(surfaceHandle_, &surface_), L"连接视频画面失败");
    Check(visual_->SetContent(surface_.Get()), L"显示视频画面失败");
    Check(composition_->Commit(), L"提交视频画面失败");
    ready_ = true;
    if (speed_ != DefaultPlaybackSpeed) {
        const double rate = static_cast<double>(speed_) / 100.0;
        engine_->SetDefaultPlaybackRate(rate);
        engine_->SetPlaybackRate(rate);
    }
    speedApplied_ = true;
    if (startTime_ > 0.05) {
        const double duration = engine_->GetDuration();
        if (std::isfinite(duration) && duration > 0.2 && startTime_ < duration - 0.1)
            engine_->SetCurrentTime(startTime_);
        startTime_ = 0.0;
    }
    if (paused_) StepToFirstFrame();
    else Check(engine_->Play(), L"开始播放失败");
}

void Player::StepToFirstFrame() {
    Check(extended_->FrameStep(TRUE), L"显示暂停视频的首帧失败");
    firstFrame_ = FirstFrame::Stepping;
}

bool Player::HandlePlaybackEvent(DWORD event) {
    if (event == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY) {
        videoFrameReady_ = true;
        return playbackValidated_;
    }
    if (!ready_ || !engine_) return false;
    if (firstFrame_ == FirstFrame::Stepping) {
        if (event != MF_MEDIA_ENGINE_EVENT_FRAMESTEPCOMPLETED) return false;
        firstFrame_ = FirstFrame::Shown;
        playbackValidated_ = true;
        if (!paused_) Check(engine_->Play(), L"恢复播放失败");
        return true;
    }
    if (event != MF_MEDIA_ENGINE_EVENT_PLAYING) return false;
    firstFrame_ = FirstFrame::Shown;
    playbackValidated_ = true;
    return true;
}

void Player::Resize(bool forceCommit) {
    if (IsImage()) {
        if (window_ && !imagePixels_.empty()) {
            const auto target = TargetOutputSize();
            if ((decodedWidth_ < width_ || decodedHeight_ < height_) &&
                (target.cx > static_cast<LONG>(decodedWidth_) || target.cy > static_cast<LONG>(decodedHeight_)) &&
                IsFile(imagePath_)) {
                try { OpenImage(imagePath_, target); } catch (...) {}
            }
            InvalidateRect(window_, nullptr, FALSE);
        }
        return;
    }
    if (!extended_ || !width_ || !height_) return;
    RECT destination{};
    GetClientRect(window_, &destination);
    const auto w = static_cast<UINT>(destination.right);
    const auto h = static_cast<UINT>(destination.bottom);
    if (!w || !h) return;
    if (videoStreamConfigured_ && lastVideoWidth_ == w && lastVideoHeight_ == h && lastVideoFit_ == fit_) {
        if (forceCommit && ready_ && composition_) composition_->Commit();
        return;
    }
    MFVideoNormalizedRect source{0, 0, 1, 1};
    if (fit_ == FitMode::Fill) {
        const auto crop = FillCrop(width_, height_, w, h);
        source = {crop.left, crop.top, crop.right, crop.bottom};
    } else if (fit_ == FitMode::Fit) {
        const double scale = std::min(static_cast<double>(w) / width_, static_cast<double>(h) / height_);
        const LONG drawW = static_cast<LONG>(width_ * scale);
        const LONG drawH = static_cast<LONG>(height_ * scale);
        destination.left = (static_cast<LONG>(w) - drawW) / 2;
        destination.top = (static_cast<LONG>(h) - drawH) / 2;
        destination.right = destination.left + drawW;
        destination.bottom = destination.top + drawH;
    }
    const MFARGB black{0, 0, 0, 255};
    Check(extended_->UpdateVideoStream(&source, &destination, &black), L"调整视频画面失败");
    lastVideoWidth_ = w;
    lastVideoHeight_ = h;
    lastVideoFit_ = fit_;
    videoStreamConfigured_ = true;
    if (ready_ && composition_) composition_->Commit();
}

void Player::SetPaused(bool paused) {
    if (paused_ == paused) return;
    if (engine_ && ready_ && firstFrame_ != FirstFrame::Stepping) {
        Check(paused ? engine_->Pause() : engine_->Play(), L"切换播放状态失败");
        if (paused && firstFrame_ == FirstFrame::Waiting) StepToFirstFrame();
        if (paused && firstFrame_ == FirstFrame::Shown && device_) {
            ComPtr<IDXGIDevice3> dxgi3;
            if (SUCCEEDED(device_.As(&dxgi3))) dxgi3->Trim();
        }
    }
    paused_ = paused;
}

void Player::SetMuted(bool muted) {
    if (muted_ == muted) return;
    if (engine_) Check(engine_->SetMuted(muted || !audioPipelineActive_), L"设置静音失败");
    muted_ = muted;
}

void Player::SetVolume(int volume) {
    if (volume < 0 || volume > 100) throw Failure(L"音量参数无效", E_INVALIDARG);
    if (volume_ == volume) return;
    if (engine_ && audioPipelineActive_)
        Check(engine_->SetVolume(static_cast<double>(volume) / 100.0), L"设置音量失败");
    volume_ = volume;
}

void Player::SetSpeed(int speed) {
    if (speed < MinPlaybackSpeed || speed > MaxPlaybackSpeed)
        throw Failure(L"播放倍速参数无效", E_INVALIDARG);
    if (speed_ == speed && (!ready_ || speedApplied_)) return;
    speed_ = speed;
    if (engine_ && ready_) {
        const double rate = static_cast<double>(speed_) / 100.0;
        engine_->SetDefaultPlaybackRate(rate);
        engine_->SetPlaybackRate(rate);
        speedApplied_ = true;
    }
}

void Player::UpdateImagePath(const fs::path& path) {
    if (isImagePath_ && !path.empty()) imagePath_ = path;
}

void Player::SetFit(FitMode fit) {
    if (fit_ == fit) return;
    const auto previous = fit_;
    fit_ = fit;
    if (IsImage()) InvalidateImageCache();
    try { Resize(); }
    catch (...) {
        fit_ = previous;
        if (IsImage()) InvalidateImageCache();
        throw;
    }
}

void Player::Close() {
    if (imageDecode_) {
        imageDecode_->canceled.store(true);
        imageDecode_.reset();
    }
    InvalidateImageCache();
    if (notify_) notify_->Detach();
    if (engine_) engine_->Shutdown();
    extended_.Reset(); engine_.Reset(); notify_.Reset();
    surface_.Reset(); visual_.Reset(); target_.Reset(); composition_.Reset();
    if (surfaceHandle_) CloseHandle(surfaceHandle_);
    surfaceHandle_ = nullptr;
    manager_.Reset(); device_.Reset();
    adapterName_.clear();
    adapterLuid_ = {};
    hasAdapterLuid_ = false;
    imagePath_.clear();
    std::vector<BYTE>().swap(imagePixels_);
    window_ = nullptr; ready_ = false; paused_ = false; isImagePath_ = false; width_ = height_ = 0;
    decodedWidth_ = decodedHeight_ = 0;
    lastVideoWidth_ = lastVideoHeight_ = 0;
    lastVideoFit_ = FitMode::Fill;
    videoStreamConfigured_ = false;
    muted_ = true; audioPipelineActive_ = false; usingNv12_ = false; speedApplied_ = false;
    volume_ = 100; speed_ = DefaultPlaybackSpeed; startTime_ = 0.0;
    videoFrameReady_ = playbackValidated_ = false;
    firstFrame_ = FirstFrame::Waiting;
}
}
