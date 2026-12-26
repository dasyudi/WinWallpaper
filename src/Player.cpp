#include "Player.h"
#include "Policy.h"
#include <d3d10.h>
#include <shlwapi.h>
#include <mferror.h>
#include <wincodec.h>
#include <new>
#include <thread>

namespace qj {
namespace {
struct DecodedImage {
    std::vector<BYTE> pixels;
    UINT width{}, height{};
};
DecodedImage DecodeImageFile(const fs::path& path) {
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
    UINT width{}, height{};
    Check(source->GetSize(&width, &height), L"读取图片尺寸失败");
    constexpr UINT maxPixels = 64'000'000;
    if (!width || !height || width > 32767 || height > 32767 || width > maxPixels / height)
        throw Failure(L"图片尺寸无效或超过 6400 万像素", E_INVALIDARG);
    ComPtr<IWICFormatConverter> converter;
    Check(factory->CreateFormatConverter(&converter), L"初始化图片像素转换失败");
    Check(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
        nullptr, 0, WICBitmapPaletteTypeCustom), L"转换图片像素失败");
    const UINT stride = width * 4;
    const UINT bytes = stride * height;
    std::vector<BYTE> pixels(bytes);
    Check(converter->CopyPixels(nullptr, stride, bytes, pixels.data()), L"解码图片失败");
    return {std::move(pixels), width, height};
}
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
void Player::Open(HWND window, HWND controller, UINT generation, const fs::path& path, bool muted, FitMode fit, int volume) {
    Close();
    window_ = window;
    fit_ = fit;
    volume_ = std::clamp(volume, 0, 100);
    if (qj::IsImage(path)) {
        isImagePath_ = true;
        if (!controller) {
            try { OpenImage(path); }
            catch (const std::bad_alloc&) { throw Failure(L"图片解码所需内存不足", E_OUTOFMEMORY); }
            Resize();
            return;
        }
        auto state = std::make_shared<ImageDecodeState>();
        imageDecode_ = state;
        std::thread([state, controller, generation, path]() {
            const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const bool comInitialized = SUCCEEDED(init);
            try {
                if (FAILED(init) && init != RPC_E_CHANGED_MODE)
                    throw Failure(L"初始化图片解码组件失败", init);
                auto decoded = DecodeImageFile(path);
                if (!state->canceled.load()) {
                    std::lock_guard guard(state->lock);
                    state->pixels = std::move(decoded.pixels);
                    state->width = decoded.width;
                    state->height = decoded.height;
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
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &device_, nullptr, nullptr), L"创建 Direct3D 11 硬件设备失败");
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
    UINT token{};
    Check(MFCreateDXGIDeviceManager(&token, &manager_), L"初始化视频设备管理器失败");
    Check(manager_->ResetDevice(device_.Get(), token), L"连接视频硬件设备失败");
    Check(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&composition_)), L"创建桌面合成设备失败");
    Check(composition_->CreateTargetForHwnd(window, TRUE, &target_), L"创建视频合成目标失败");
    Check(composition_->CreateVisual(&visual_), L"创建视频画面失败");
    Check(target_->SetRoot(visual_.Get()), L"设置视频合成目标失败");
    ComPtr<IMFAttributes> attributes;
    Check(MFCreateAttributes(&attributes, 4), L"创建播放器参数失败");
    notify_.Attach(new MediaNotify(controller, generation));
    Check(attributes->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify_.Get()), L"设置视频回调失败");
    Check(attributes->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, manager_.Get()), L"设置硬件视频设备失败");
    Check(attributes->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM), L"设置视频格式失败");
    ComPtr<IMFMediaEngineClassFactory> factory;
    Check(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&factory)), L"创建 Windows 视频引擎失败");
    Check(factory->CreateInstance(0, attributes.Get(), &engine_), L"创建视频播放器失败");
    Check(engine_.As(&extended_), L"初始化视频扩展接口失败");
    Check(engine_->SetMuted(muted), L"设置静音失败");
    Check(engine_->SetVolume(static_cast<double>(volume_) / 100.0), L"设置音量失败");
    Check(engine_->SetLoop(TRUE), L"设置循环播放失败");
    Check(engine_->SetAutoPlay(FALSE), L"设置播放行为失败");
    std::wstring url(32768, L'\0');
    DWORD length = static_cast<DWORD>(url.size());
    Check(UrlCreateFromPathW(path.c_str(), url.data(), &length, 0), L"读取视频路径失败");
    BSTR source = SysAllocString(url.c_str());
    if (!source) throw Failure(L"分配视频路径失败", E_OUTOFMEMORY);
    const HRESULT hr = engine_->SetSource(source);
    SysFreeString(source);
    Check(hr, L"打开视频失败");
}
void Player::OpenImage(const fs::path& path) {
    auto decoded = DecodeImageFile(path);
    imagePixels_ = std::move(decoded.pixels);
    width_ = decoded.width;
    height_ = decoded.height;
    ready_ = true;
}
void Player::FinishImageDecode() {
    auto state = std::move(imageDecode_);
    if (!state) return;
    std::lock_guard guard(state->lock);
    if (state->error) throw *state->error;
    imagePixels_ = std::move(state->pixels);
    width_ = state->width;
    height_ = state->height;
    ready_ = !imagePixels_.empty();
    Resize();
}
void Player::PaintImage(HDC dc, RECT destination) const {
    const LONG w = destination.right - destination.left;
    const LONG h = destination.bottom - destination.top;
    if (imagePixels_.empty() || w <= 0 || h <= 0) return;
    int x{}, y{}, sourceW = static_cast<int>(width_), sourceH = static_cast<int>(height_);
    if (fit_ == FitMode::Fill) {
        const auto crop = FillCrop(width_, height_, static_cast<UINT>(w), static_cast<UINT>(h));
        x = static_cast<int>(crop.left * static_cast<float>(width_));
        y = static_cast<int>(crop.top * static_cast<float>(height_));
        sourceW = std::max(1, static_cast<int>(crop.right * static_cast<float>(width_)) - x);
        sourceH = std::max(1, static_cast<int>(crop.bottom * static_cast<float>(height_)) - y);
    } else if (fit_ == FitMode::Fit) {
        FillRect(dc, &destination, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        const double scale = std::min(static_cast<double>(w) / width_, static_cast<double>(h) / height_);
        const LONG drawW = std::max(1L, static_cast<LONG>(width_ * scale));
        const LONG drawH = std::max(1L, static_cast<LONG>(height_ * scale));
        destination.left += (w - drawW) / 2;
        destination.top += (h - drawH) / 2;
        destination.right = destination.left + drawW;
        destination.bottom = destination.top + drawH;
    }
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = static_cast<LONG>(width_);
    bitmap.bmiHeader.biHeight = -static_cast<LONG>(height_);
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    StretchDIBits(dc, destination.left, destination.top, destination.right - destination.left,
        destination.bottom - destination.top, x, y, sourceW, sourceH, imagePixels_.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY);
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
        if (paused_) {
            playbackValidated_ = true;
            return true;
        }
        Check(engine_->Play(), L"恢复播放失败");
        return false;
    }
    if (event != MF_MEDIA_ENGINE_EVENT_PLAYING) return false;
    firstFrame_ = FirstFrame::Shown;
    playbackValidated_ = true;
    return true;
}
void Player::Resize() {
    if (IsImage()) {
        if (window_) InvalidateRect(window_, nullptr, FALSE);
        return;
    }
    if (!extended_ || !width_ || !height_) return;
    RECT destination{};
    GetClientRect(window_, &destination);
    const auto w = static_cast<UINT>(destination.right);
    const auto h = static_cast<UINT>(destination.bottom);
    if (!w || !h) return;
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
}
void Player::SetPaused(bool paused) {
    if (paused_ == paused) return;
    if (engine_ && ready_ && firstFrame_ != FirstFrame::Stepping) {
        Check(paused ? engine_->Pause() : engine_->Play(), L"切换播放状态失败");
        if (paused && firstFrame_ == FirstFrame::Waiting) StepToFirstFrame();
    }
    paused_ = paused;
}
void Player::SetMuted(bool muted) { if (engine_) Check(engine_->SetMuted(muted), L"设置静音失败"); }
void Player::SetVolume(int volume) {
    volume_ = std::clamp(volume, 0, 100);
    if (engine_) Check(engine_->SetVolume(static_cast<double>(volume_) / 100.0), L"设置音量失败");
}
void Player::SetFit(FitMode fit) {
    const auto previous = fit_;
    fit_ = fit;
    try { Resize(); } catch (...) { fit_ = previous; throw; }
}
void Player::Close() {
    if (imageDecode_) {
        imageDecode_->canceled.store(true);
        imageDecode_.reset();
    }
    if (notify_) notify_->Detach();
    if (engine_) engine_->Shutdown();
    extended_.Reset(); engine_.Reset(); notify_.Reset();
    surface_.Reset(); visual_.Reset(); target_.Reset(); composition_.Reset();
    if (surfaceHandle_) CloseHandle(surfaceHandle_);
    surfaceHandle_ = nullptr;
    manager_.Reset(); device_.Reset();
    std::vector<BYTE>().swap(imagePixels_);
    window_ = nullptr; ready_ = false; paused_ = false; isImagePath_ = false; width_ = height_ = 0; volume_ = 100;
    videoFrameReady_ = playbackValidated_ = false;
    firstFrame_ = FirstFrame::Waiting;
}
}
