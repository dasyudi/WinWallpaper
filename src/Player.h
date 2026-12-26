#pragma once
#include "Common.h"
#include "Settings.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfmediaengine.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dcomp.h>
#include <memory>
#include <mutex>
#include <optional>

namespace qj {
class MediaNotify;
class Player {
public:
    friend class SmokeTest;
    friend int RunDesktopSwitchTest(const fs::path& first, const fs::path& second, const fs::path& directory);
    Player();
    ~Player();
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;
    void Open(HWND window, HWND controller, UINT generation, const fs::path& path, bool muted, FitMode fit, int volume = 100);
    void Ready();
    void FinishImageDecode();
    // Returns true once a pending wallpaper is ready to be saved.
    bool HandlePlaybackEvent(DWORD event);
    void Resize();
    void PaintImage(HDC dc, RECT destination) const;
    void SetPaused(bool paused);
    void SetMuted(bool muted);
    void SetVolume(int volume);
    void SetFit(FitMode fit);
    void Close();
    bool IsReady() const { return ready_; }
    bool HasVideoFrame() const { return videoFrameReady_; }
    bool IsImage() const { return isImagePath_ || !imagePixels_.empty(); }
    bool IsPaused() const { return IsImage() ? paused_ : !engine_ || engine_->IsPaused(); }
    bool IsMuted() const { return engine_ && engine_->GetMuted(); }
    double Time() const { return engine_ ? engine_->GetCurrentTime() : 0; }
    double Duration() const { return engine_ ? engine_->GetDuration() : 0; }
    bool Loops() const { return engine_ && engine_->GetLoop(); }
    UINT Width() const { return width_; }
    UINT Height() const { return height_; }
    std::wstring AdapterName() const { return adapterName_; }
private:
    enum class FirstFrame { Waiting, Stepping, Shown };
    struct ImageDecodeState {
        std::atomic<bool> canceled{};
        std::mutex lock;
        std::vector<BYTE> pixels;
        UINT width{}, height{};
        std::optional<Failure> error;
    };
    void OpenImage(const fs::path& path);
    void StepToFirstFrame();
    HWND window_{};
    bool ready_{}, paused_{}, isImagePath_{};
    bool videoFrameReady_{}, playbackValidated_{};
    FirstFrame firstFrame_{FirstFrame::Waiting};
    DWORD width_{}, height_{};
    int volume_{100};
    FitMode fit_{};
    HANDLE surfaceHandle_{};
    std::vector<BYTE> imagePixels_;
    std::shared_ptr<ImageDecodeState> imageDecode_;
    std::wstring adapterName_;
    ComPtr<ID3D11Device> device_;
    ComPtr<IMFDXGIDeviceManager> manager_;
    ComPtr<IMFMediaEngine> engine_;
    ComPtr<IMFMediaEngineEx> extended_;
    ComPtr<MediaNotify> notify_;
    ComPtr<IDCompositionDevice> composition_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual> visual_;
    ComPtr<IUnknown> surface_;
};
}
