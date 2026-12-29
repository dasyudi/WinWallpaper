#include "Player.h"
#include "Policy.h"
#include <d3d10.h>
#include <dxgi1_3.h>
#include <shlwapi.h>
#include <mferror.h>
#include <cmath>
#include <cstdint>
#include <new>

namespace qj {
namespace {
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

constexpr uint32_t Mp4FourCC(char a, char b, char c, char d) {
    return (static_cast<uint32_t>(static_cast<unsigned char>(a)) << 24) |
        (static_cast<uint32_t>(static_cast<unsigned char>(b)) << 16) |
        (static_cast<uint32_t>(static_cast<unsigned char>(c)) << 8) |
        static_cast<uint32_t>(static_cast<unsigned char>(d));
}
uint32_t ReadBE32(const unsigned char* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
        (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}
uint64_t ReadBE64(const unsigned char* p) {
    return (static_cast<uint64_t>(ReadBE32(p)) << 32) | ReadBE32(p + 4);
}
struct Mp4FileReader {
    HANDLE handle{INVALID_HANDLE_VALUE};
    uint64_t size{};
    ~Mp4FileReader() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
    bool Open(const fs::path& path) {
        handle = CreateFileW(path.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER li{};
        if (!GetFileSizeEx(handle, &li) || li.QuadPart <= 0) return false;
        size = static_cast<uint64_t>(li.QuadPart);
        return true;
    }
    bool ReadAt(uint64_t offset, void* dst, uint32_t bytes) const {
        if (offset > size || bytes > size - offset) return false;
        LARGE_INTEGER pos{};
        pos.QuadPart = static_cast<LONGLONG>(offset);
        if (!SetFilePointerEx(handle, pos, nullptr, FILE_BEGIN)) return false;
        DWORD read{};
        return ReadFile(handle, dst, bytes, &read, nullptr) && read == bytes;
    }
    bool ReadBoxHeader(uint64_t offset, uint64_t limit, uint32_t& type, uint64_t& payloadOffset, uint64_t& boxEnd) const {
        if (offset + 8 > limit) return false;
        unsigned char header[16]{};
        if (!ReadAt(offset, header, 8)) return false;
        uint64_t boxSize = ReadBE32(header);
        type = ReadBE32(header + 4);
        uint64_t headerSize = 8;
        if (boxSize == 1) {
            if (offset + 16 > limit || !ReadAt(offset + 8, header + 8, 8)) return false;
            boxSize = ReadBE64(header + 8);
            headerSize = 16;
        } else if (boxSize == 0) {
            boxSize = limit - offset;
        }
        if (boxSize < headerSize || boxSize > limit - offset) return false;
        payloadOffset = offset + headerSize;
        boxEnd = offset + boxSize;
        return true;
    }
};
struct Mp4TrackTiming {
    static constexpr uint32_t MaxTableEntries = 262144;
    bool isVideo{};
    uint32_t timescale{};
    bool hasStss{};
    std::vector<std::pair<uint32_t, uint32_t>> stts;
    std::vector<uint32_t> stss;
    bool ParseContainer(const Mp4FileReader& file, uint64_t start, uint64_t end, int depth = 0) {
        if (depth > 8) return true;
        uint64_t pos = start;
        while (pos + 8 <= end) {
            uint32_t type{};
            uint64_t payload{}, boxEnd{};
            if (!file.ReadBoxHeader(pos, end, type, payload, boxEnd)) return false;
            const uint64_t payloadSize = boxEnd - payload;
            if (type == Mp4FourCC('m', 'd', 'i', 'a') || type == Mp4FourCC('m', 'i', 'n', 'f') ||
                type == Mp4FourCC('s', 't', 'b', 'l')) {
                ParseContainer(file, payload, boxEnd, depth + 1);
            } else if (type == Mp4FourCC('h', 'd', 'l', 'r') && payloadSize >= 12) {
                unsigned char buf[12]{};
                if (file.ReadAt(payload, buf, 12) && ReadBE32(buf + 8) == Mp4FourCC('v', 'i', 'd', 'e'))
                    isVideo = true;
            } else if (type == Mp4FourCC('m', 'd', 'h', 'd') && payloadSize >= 16) {
                unsigned char buf[28]{};
                const uint32_t toRead = static_cast<uint32_t>(std::min<uint64_t>(payloadSize, sizeof(buf)));
                if (file.ReadAt(payload, buf, toRead)) {
                    if (buf[0] == 0 && toRead >= 16) timescale = ReadBE32(buf + 12);
                    else if (buf[0] == 1 && toRead >= 24) timescale = ReadBE32(buf + 20);
                }
            } else if (type == Mp4FourCC('s', 't', 't', 's') && payloadSize >= 8) {
                unsigned char hdr[8]{};
                if (file.ReadAt(payload, hdr, 8)) {
                    const uint32_t count = ReadBE32(hdr + 4);
                    if (count <= MaxTableEntries && 8ULL + static_cast<uint64_t>(count) * 8ULL <= payloadSize) {
                        std::vector<unsigned char> raw(static_cast<size_t>(count) * 8);
                        if (count == 0 || file.ReadAt(payload + 8, raw.data(), static_cast<uint32_t>(raw.size()))) {
                            stts.clear();
                            stts.reserve(count);
                            for (uint32_t i = 0; i < count; ++i)
                                stts.emplace_back(ReadBE32(raw.data() + i * 8), ReadBE32(raw.data() + i * 8 + 4));
                        }
                    }
                }
            } else if (type == Mp4FourCC('s', 't', 's', 's') && payloadSize >= 8) {
                hasStss = true;
                unsigned char hdr[8]{};
                if (file.ReadAt(payload, hdr, 8)) {
                    const uint32_t count = ReadBE32(hdr + 4);
                    if (count <= MaxTableEntries && 8ULL + static_cast<uint64_t>(count) * 4ULL <= payloadSize) {
                        std::vector<unsigned char> raw(static_cast<size_t>(count) * 4);
                        if (count == 0 || file.ReadAt(payload + 8, raw.data(), static_cast<uint32_t>(raw.size()))) {
                            stss.clear();
                            stss.reserve(count);
                            for (uint32_t i = 0; i < count; ++i)
                                stss.push_back(ReadBE32(raw.data() + i * 4));
                        }
                    }
                }
            }
            pos = boxEnd;
        }
        return true;
    }
};
} // namespace

std::optional<double> FindNearestMp4Keyframe(const fs::path& path, double targetSeconds, double duration) {
    if (path.empty() || !std::isfinite(targetSeconds) || targetSeconds <= 0.0 ||
        !std::isfinite(duration) || duration <= 0.2)
        return std::nullopt;
    const auto ext = FileExtension(path);
    if (ext != L".mp4" && ext != L".m4v" && ext != L".mov") return std::nullopt;
    Mp4FileReader file;
    if (!file.Open(path)) return std::nullopt;
    uint64_t pos = 0, moovStart = 0, moovEnd = 0;
    while (pos + 8 <= file.size) {
        uint32_t type{};
        uint64_t payload{}, boxEnd{};
        if (!file.ReadBoxHeader(pos, file.size, type, payload, boxEnd)) return std::nullopt;
        if (type == Mp4FourCC('m', 'o', 'o', 'v')) { moovStart = payload; moovEnd = boxEnd; break; }
        pos = boxEnd;
    }
    if (!moovEnd) return std::nullopt;
    pos = moovStart;
    while (pos + 8 <= moovEnd) {
        uint32_t type{};
        uint64_t payload{}, boxEnd{};
        if (!file.ReadBoxHeader(pos, moovEnd, type, payload, boxEnd)) return std::nullopt;
        if (type == Mp4FourCC('t', 'r', 'a', 'k')) {
            Mp4TrackTiming track;
            track.ParseContainer(file, payload, boxEnd);
            if (track.isVideo && track.timescale > 0 && !track.stts.empty()) {
                const double upperBound = std::max(0.0, duration - 0.15);
                if (!track.hasStss) return std::clamp(targetSeconds, 0.0, upperBound);
                if (track.stss.empty()) return 0.0;
                std::sort(track.stss.begin(), track.stss.end());
                double bestTime = 0.0;
                double bestDist = std::abs(targetSeconds);
                uint64_t sampleIndex = 1;
                uint64_t dts = 0;
                size_t kIdx = 0;
                for (const auto& [count, delta] : track.stts) {
                    const uint64_t runEnd = sampleIndex + count;
                    while (kIdx < track.stss.size() && track.stss[kIdx] < runEnd) {
                        if (track.stss[kIdx] >= sampleIndex) {
                            const uint64_t offsetInRun = track.stss[kIdx] - sampleIndex;
                            const double kfSec = static_cast<double>(dts + offsetInRun * delta) /
                                static_cast<double>(track.timescale);
                            if (kfSec <= upperBound) {
                                const double dist = std::abs(kfSec - targetSeconds);
                                if (dist < bestDist) { bestDist = dist; bestTime = kfSec; }
                            }
                        }
                        ++kIdx;
                    }
                    dts += static_cast<uint64_t>(count) * delta;
                    sampleIndex = runEnd;
                    if (kIdx >= track.stss.size()) break;
                }
                return bestTime;
            }
        }
        pos = boxEnd;
    }
    return std::nullopt;
}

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
            code == MF_MEDIA_ENGINE_EVENT_SEEKED ||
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
    if (!hasAdapterLuid_ || !device_) return true;
    const auto primary = FindPrimaryMonitorAdapter();
    if (!primary) return true;
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(primary->GetDesc1(&desc))) return true;
    return desc.AdapterLuid.LowPart == adapterLuid_.LowPart &&
        desc.AdapterLuid.HighPart == adapterLuid_.HighPart;
}

void Player::Open(HWND window, HWND controller, UINT generation, const fs::path& path, bool muted, FitMode fit,
    int volume, bool temporarilyMuted, double startTime, int speed, bool snapToKeyframe) {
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
    snapToKeyframe_ = snapToKeyframe;
    sourcePath_ = path;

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

void Player::Ready() {
    if (ready_) return;
    Check(engine_->GetNativeVideoSize(&width_, &height_), L"读取视频尺寸失败");
    if (!width_ || !height_) throw Failure(L"文件没有可播放的视频画面", MF_E_INVALIDMEDIATYPE);
    videoFrameReady_ = false;
    surfacePresented_ = false;
    seekingOnOpen_ = false;
    Check(extended_->EnableWindowlessSwapchainMode(TRUE), L"启用视频交换链失败");
    Resize();
    Check(extended_->GetVideoSwapchainHandle(&surfaceHandle_), L"读取视频交换链失败");
    Check(composition_->CreateSurfaceFromHandle(surfaceHandle_, &surface_), L"连接视频画面失败");
    ready_ = true;
    if (speed_ != DefaultPlaybackSpeed) {
        const double rate = static_cast<double>(speed_) / 100.0;
        engine_->SetDefaultPlaybackRate(rate);
        engine_->SetPlaybackRate(rate);
    }
    speedApplied_ = true;
    if (startTime_ > 0.05) {
        const double duration = engine_->GetDuration();
        if (std::isfinite(duration) && duration > 0.2 && startTime_ < duration - 0.1) {
            double seekTarget = startTime_;
            if (snapToKeyframe_) {
                if (const auto snapped = FindNearestMp4Keyframe(sourcePath_, startTime_, duration)) {
                    seekTarget = *snapped > 0.05 ? std::min(*snapped + 0.005, duration - 0.1) : 0.0;
                }
            }
            if (seekTarget > 0.05) {
                HRESULT seekHr = extended_->SetCurrentTimeEx(seekTarget, MF_MEDIA_ENGINE_SEEK_MODE_APPROXIMATE);
                if (FAILED(seekHr)) seekHr = engine_->SetCurrentTime(seekTarget);
                if (SUCCEEDED(seekHr) && engine_->IsSeeking())
                    seekingOnOpen_ = true;
            }
        }
        startTime_ = 0.0;
    }
    if (paused_) StepToFirstFrame();
    else Check(engine_->Play(), L"开始播放失败");
}

void Player::PresentSurface() {
    if (surfacePresented_ || !ready_ || !visual_ || !surface_ || !composition_) return;
    Check(visual_->SetContent(surface_.Get()), L"显示视频画面失败");
    Check(composition_->Commit(), L"提交视频画面失败");
    surfacePresented_ = true;
}

void Player::EnsureSurfacePresented() {
    if (!surfacePresented_) {
        seekingOnOpen_ = false;
        PresentSurface();
    }
}

void Player::StepToFirstFrame() {
    Check(extended_->FrameStep(TRUE), L"显示暂停视频的首帧失败");
    firstFrame_ = FirstFrame::Stepping;
}

bool Player::HandlePlaybackEvent(DWORD event) {
    if (event == MF_MEDIA_ENGINE_EVENT_SEEKED) {
        seekingOnOpen_ = false;
        if (ready_ && (videoFrameReady_ || firstFrame_ == FirstFrame::Shown))
            PresentSurface();
        return playbackValidated_ && surfacePresented_;
    }
    if (event == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY) {
        videoFrameReady_ = true;
        if (ready_ && (!seekingOnOpen_ || (engine_ && !engine_->IsSeeking()))) {
            seekingOnOpen_ = false;
            PresentSurface();
        }
        return playbackValidated_ && surfacePresented_;
    }
    if (!ready_ || !engine_) return false;
    if (firstFrame_ == FirstFrame::Stepping) {
        if (event != MF_MEDIA_ENGINE_EVENT_FRAMESTEPCOMPLETED) return false;
        firstFrame_ = FirstFrame::Shown;
        playbackValidated_ = true;
        if (!seekingOnOpen_ || !engine_->IsSeeking()) {
            seekingOnOpen_ = false;
            PresentSurface();
        }
        if (!paused_) Check(engine_->Play(), L"恢复播放失败");
        return surfacePresented_;
    }
    if (event != MF_MEDIA_ENGINE_EVENT_PLAYING) return false;
    firstFrame_ = FirstFrame::Shown;
    playbackValidated_ = true;
    if (videoFrameReady_ && (!seekingOnOpen_ || !engine_->IsSeeking())) {
        seekingOnOpen_ = false;
        PresentSurface();
    }
    return surfacePresented_;
}

void Player::Resize(bool forceCommit) {
    if (!extended_ || !width_ || !height_) return;
    RECT destination{};
    GetClientRect(window_, &destination);
    const auto w = static_cast<UINT>(destination.right);
    const auto h = static_cast<UINT>(destination.bottom);
    if (!w || !h) return;
    if (videoStreamConfigured_ && lastVideoWidth_ == w && lastVideoHeight_ == h && lastVideoFit_ == fit_) {
        if (forceCommit && surfacePresented_ && composition_) composition_->Commit();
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
    if (surfacePresented_ && composition_) composition_->Commit();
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

void Player::SetFit(FitMode fit) {
    if (fit_ == fit) return;
    const auto previous = fit_;
    fit_ = fit;
    try { Resize(); }
    catch (...) {
        fit_ = previous;
        throw;
    }
}

void Player::Close() {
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
    window_ = nullptr; ready_ = false; paused_ = false; width_ = height_ = 0;
    lastVideoWidth_ = lastVideoHeight_ = 0;
    lastVideoFit_ = FitMode::Fill;
    videoStreamConfigured_ = false;
    muted_ = true; audioPipelineActive_ = false; usingNv12_ = false; speedApplied_ = false;
    volume_ = 100; speed_ = DefaultPlaybackSpeed; startTime_ = 0.0; snapToKeyframe_ = false;
    sourcePath_.clear();
    videoFrameReady_ = playbackValidated_ = surfacePresented_ = seekingOnOpen_ = false;
    firstFrame_ = FirstFrame::Waiting;
}
}
