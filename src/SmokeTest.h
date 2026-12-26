#pragma once
#include "Common.h"
#include "CoverageProbe.h"
#include <fstream>
namespace qj {
class App;
class SmokeTest {
public:
    SmokeTest(App& app, fs::path directory);
    void Tick();
    void Fail(const Failure& failure);
    int ExitCode() const { return failed_ ? 1 : 0; }
private:
    void Expect(bool condition, const char* name);
    void Finish();
    void LaunchProbe(bool maximized);
    void LaunchCoverageProbe();
    void TestStartupRegistration();
    App& app_;
    fs::path directory_;
    std::ofstream report_;
    ULONGLONG started_{}, stageTime_{};
    int stage_{};
    bool failed_{};
    double timeBefore_{};
    HWND fullscreen_{};
    HANDLE probeProcess_{};
    ULONGLONG cpuBefore_{}, sampleBefore_{};
    bool desktopToggled_{};
    HWND originalForeground_{};
    POINT originalCursor_{};
    bool captured_{};
    CoverageProbeMode coverageMode_{CoverageProbeMode::Windowed};
};
int RunFullscreenProbe();
int RunStartupTest(const fs::path& directory);
int RunSettingsTest(const fs::path& directory);
int RunAudioTest(const fs::path& video, const fs::path& directory);
int RunPausedSwitchTest(const fs::path& video, const fs::path& directory);
int RunDesktopSwitchTest(const fs::path& first, const fs::path& second, const fs::path& directory);
int RunMaximizedProbe();
int CaptureWindowForTest(DWORD process, const fs::path& path);
}
