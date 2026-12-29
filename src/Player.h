#pragma once
#include "Common.h"
#include "Settings.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfmediaengine.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dcomp.h>
#include <optional>

namespace qj {
void EnsureMediaFoundation();
void ShutdownMediaFoundation();
std::optional<double> FindNearestMp4Keyframe(const fs::path& path, double targetSeconds, double duration);
class MediaNotify;
class Player {
public:
    friend class SmokeTest;
    friend int RunSettingsTest(const fs::path& directory);
    friend int RunAudioTest(const fs::path& video, const fs::path& directory);
    friend int RunDesktopSwitchTest(const fs::path& first, const fs::path& second, const fs::path& directory);
    Player();
    ~Player();
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;
    void ShareGraphicsFrom(const Player& other);
    void Open(HWND window, HWND controller, UINT generation, const fs::path& path, bool muted, FitMode fit,
        int volume = 100, bool temporarilyMuted = false, double startTime = 0.0, int speed = DefaultPlaybackSpeed,
        bool snapToKeyframe = false);
    void Ready();
    // Returns true once a pending wallpaper is ready to be saved.
    bool HandlePlaybackEvent(DWORD event);
    void EnsureSurfacePresented();
    void Resize(bool forceCommit = false);
    void SetPaused(bool paused);
    void SetMuted(bool muted);
    void SetVolume(int volume);
    void SetSpeed(int speed);
    void SetFit(FitMode fit);
    bool MatchesPrimaryAdapter() const;
    void Close();
    bool IsReady() const { return ready_; }
    bool HasVideoFrame() const { return videoFrameReady_; }
    bool HasPlaybackValidated() const { return playbackValidated_; }
    bool HasFirstFrameShown() const { return firstFrame_ == FirstFrame::Shown; }
    bool HasSurfacePresented() const { return surfacePresented_; }
    bool IsPaused() const { return !engine_ || engine_->IsPaused(); }
    bool IsMuted() const { return engine_ && (muted_ || engine_->GetMuted()); }
    int Volume() const { return volume_; }
    int Speed() const { return speed_; }
    bool HasAudioPipeline() const { return engine_ && audioPipelineActive_; }
    bool EngineHasAudio() const { return engine_ && engine_->HasAudio(); }
    bool UsesNv12Output() const { return usingNv12_; }
    double Time() const { return engine_ ? engine_->GetCurrentTime() : 0; }
    double Duration() const { return engine_ ? engine_->GetDuration() : 0; }
    bool Loops() const { return engine_ && engine_->GetLoop(); }
    UINT Width() const { return width_; }
    UINT Height() const { return height_; }
    std::wstring AdapterName() const { return adapterName_; }
private:
    enum class FirstFrame { Waiting, Stepping, Shown };
    void PresentSurface();
    void StepToFirstFrame();
    HWND window_{};
    bool ready_{}, paused_{};
    bool muted_{true}, audioPipelineActive_{}, usingNv12_{}, speedApplied_{};
    int volume_{100}, speed_{DefaultPlaybackSpeed};
    double startTime_{};
    bool snapToKeyframe_{};
    fs::path sourcePath_;
    bool videoFrameReady_{}, playbackValidated_{}, surfacePresented_{}, seekingOnOpen_{};
    FirstFrame firstFrame_{FirstFrame::Waiting};
    DWORD width_{}, height_{};
    UINT lastVideoWidth_{}, lastVideoHeight_{};
    FitMode lastVideoFit_{FitMode::Fill};
    bool videoStreamConfigured_{};
    FitMode fit_{};
    HANDLE surfaceHandle_{};
    std::wstring adapterName_;
    LUID adapterLuid_{};
    bool hasAdapterLuid_{};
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
