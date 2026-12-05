#pragma once
namespace qj {
enum class PauseReason { None, Manual, Locked, DisplayOff, Suspended, Fullscreen, WindowCovered };
struct PolicyState {
    bool manual{}, locked{}, displayOff{}, suspended{}, fullscreen{}, pauseFullscreen{true};
    bool windowCovered{};
};
constexpr PauseReason EvaluatePolicy(const PolicyState& state) {
    if (state.manual) return PauseReason::Manual;
    if (state.locked) return PauseReason::Locked;
    if (state.displayOff) return PauseReason::DisplayOff;
    if (state.suspended) return PauseReason::Suspended;
    if (state.pauseFullscreen && state.fullscreen) return PauseReason::Fullscreen;
    if (state.pauseFullscreen && state.windowCovered) return PauseReason::WindowCovered;
    return PauseReason::None;
}
struct VideoRect { float left{0}, top{0}, right{1}, bottom{1}; };
constexpr VideoRect FillCrop(unsigned width, unsigned height, unsigned targetWidth, unsigned targetHeight) {
    VideoRect result;
    if (!width || !height || !targetWidth || !targetHeight) return result;
    const float sourceAspect = static_cast<float>(width) / static_cast<float>(height);
    const float targetAspect = static_cast<float>(targetWidth) / static_cast<float>(targetHeight);
    if (sourceAspect > targetAspect) {
        result.left = (1.0f - targetAspect / sourceAspect) / 2.0f;
        result.right = 1.0f - result.left;
    } else {
        result.top = (1.0f - sourceAspect / targetAspect) / 2.0f;
        result.bottom = 1.0f - result.top;
    }
    return result;
}
}
