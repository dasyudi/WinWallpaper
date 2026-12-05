using System.Diagnostics;
using System.Runtime.InteropServices;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Automation.Provider;

namespace Wallpaper.UI;

internal sealed record UiTestOptions(string ReportDirectory, string Video)
{
    public string DataDirectory { get; } = Path.Combine(ReportDirectory, "data-" + Guid.NewGuid().ToString("N"));
}

public sealed partial class MainWindow
{
    private async Task RunUiTestsAsync(UiTestOptions options)
    {
        Directory.CreateDirectory(options.ReportDirectory);
        GetCursorPos(out var savedCursor);
        using var report = new StreamWriter(Path.Combine(options.ReportDirectory, "ui-test.txt"));
        report.WriteLine($"Initial window size: {AppWindow.Size.Width}x{AppWindow.Size.Height}");
        void Expect(bool condition, string label)
        {
            report.WriteLine($"{(condition ? "PASS" : "FAIL")} {label}");
            report.Flush();
            if (!condition) throw new InvalidOperationException(label);
        }
        async Task AwaitState(Func<CoreState, bool> predicate)
        {
            var clock = Stopwatch.StartNew();
            while (clock.Elapsed < TimeSpan.FromSeconds(15))
            {
                ApplyState(await core.ReadAsync());
                if (predicate(state)) return;
                await Task.Delay(150);
            }
            throw new TimeoutException($"Playback state timed out: {state.Status}");
        }
        static void Invoke(Button button)
        {
            var peer = new ButtonAutomationPeer(button);
            ((IInvokeProvider)peer.GetPattern(PatternInterface.Invoke)).Invoke();
        }
        async Task Capture(string filename)
        {
            await Task.Delay(500);
            var start = new ProcessStartInfo(Path.Combine(AppContext.BaseDirectory, "WinWallpaper.Core.exe"))
                { UseShellExecute = false, CreateNoWindow = true };
            start.ArgumentList.Add("--capture-window");
            start.ArgumentList.Add(Environment.ProcessId.ToString());
            start.ArgumentList.Add(Path.Combine(options.ReportDirectory, filename));
            using var process = Process.Start(start) ?? throw new IOException("Screenshot helper did not start.");
            await process.WaitForExitAsync();
            Expect(process.ExitCode == 0, $"actual WinUI screenshot: {filename}");
        }
        try
        {
            ApplyState(await core.ReadAsync());
            Expect(SystemBackdrop is Microsoft.UI.Xaml.Media.MicaBackdrop && Navigation is NavigationView,
                "official WinUI 3 NavigationView and Mica instantiated");
            Expect(videos.Count == 0 && EmptyState.Visibility == Visibility.Visible && !ErrorBar.IsOpen,
                "isolated session opens empty without a connection error");
            var snapshot = state;
            bool InvalidState(CoreState candidate)
            {
                try { _ = CoreClient.ValidateState(candidate, snapshot.ProcessId); return false; }
                catch (IOException) { return true; }
            }
            Expect(InvalidState(snapshot with { Version = "0.2.5" }) &&
                InvalidState(snapshot with { ProcessId = snapshot.ProcessId + 1 }) &&
                InvalidState(snapshot with { Protocol = 999 }),
                "incompatible versions, protocols and stale process snapshots are rejected");
            Expect(InvalidState(snapshot with { Videos = null! }) &&
                InvalidState(snapshot with { Videos = ["relative.mp4"] }) &&
                InvalidState(snapshot with { Fit = 99 }), "malformed snapshots cannot enter the view model");
            var clean = CoreClient.ValidateState(snapshot with { Videos = [options.Video, options.Video.ToUpperInvariant()] }, snapshot.ProcessId);
            Expect(clean.Videos.Length == 1, "duplicate snapshot paths cannot create duplicate library rows");
            ApplyState(await core.SendAsync("import", options.Video));
            await AwaitState(value => value.Running &&
                (value.Status.StartsWith("正在播放", StringComparison.Ordinal) ||
                 value.Status.StartsWith("已自动暂停", StringComparison.Ordinal)));
            Expect(videos.Count == 1 && PauseButton.IsEnabled && CurrentTitle.Text == Path.GetFileNameWithoutExtension(options.Video),
                "native IPC imports video and updates the WinUI library");
            var rejected = false;
            try { await core.SendAsync("stop", "unexpected"); }
            catch (CoreCommandException error) { rejected = error.State.Running && error.State.Active == options.Video; }
            Expect(rejected, "native command rejection reaches the client without stopping playback");
            rejected = false;
            try { await core.SendAsync("startup", "1"); }
            catch (CoreCommandException error) { rejected = error.State.Error.Contains("测试会话", StringComparison.Ordinal); }
            Expect(rejected, "operational command failure is returned without modifying startup");
            ApplyState(await core.SendAsync("mute", "1"));
            Expect(state.Error.Length == 0 && !ErrorBar.IsOpen, "successful retry clears the command error in the UI");
            await LoadThumbnailsAsync();
            Expect(videos[0].Thumbnail is not null && CurrentThumbnail.Source is not null,
                "Windows video thumbnails populate library and current desktop");
            Root.RequestedTheme = ElementTheme.Dark;
            VideosGrid.SelectedIndex = 0;
            VideosGrid.UpdateLayout();
            if (VideosGrid.ContainerFromIndex(0) is GridViewItem selected)
                report.WriteLine($"Selection: index={VideosGrid.SelectedIndex}, selected={selected.IsSelected}, size={selected.ActualWidth}x{selected.ActualHeight}, corner={selected.CornerRadius}");
            await Capture("library-dark.png");
            if (VideosGrid.ContainerFromIndex(0) is GridViewItem hovered)
            {
                var point = hovered.TransformToVisual(Root).TransformPoint(
                    new Windows.Foundation.Point(hovered.ActualWidth / 2, hovered.ActualHeight / 2));
                var scale = Root.XamlRoot.RasterizationScale;
                SetCursorPos(AppWindow.Position.X + (int)(point.X * scale),
                    AppWindow.Position.Y + (int)(point.Y * scale));
            }
            await Capture("library-selected-hover.png");
            Root.RequestedTheme = ElementTheme.Light;
            await Capture("library-selected-light.png");
            Root.RequestedTheme = ElementTheme.Dark;
            Invoke(PauseButton);
            await AwaitState(value => value.ManualPaused);
            Expect(PauseLabel.Text == "恢复", "native WinUI pause button pauses core playback");
            Invoke(PauseButton);
            await AwaitState(value => !value.ManualPaused);
            Expect(PauseLabel.Text == "暂停", "native WinUI resume button resumes core playback");
            Navigation.SelectedItem = Navigation.MenuItems[1];
            MuteToggle.IsOn = false;
            await AwaitState(value => !value.Muted);
            Expect(!MuteToggle.IsOn, "ToggleSwitch persists mute preference through native IPC");
            CoverageSelector.SelectedIndex = 2;
            await AwaitState(value => value.PauseFullscreen && value.ReleaseOnCover);
            Expect(CoverageSelector.SelectedIndex == 2, "ComboBox persists stop and release resources choice");
            if (AppWindow.Presenter is OverlappedPresenter coveragePresenter)
            {
                coveragePresenter.Maximize();
                await AwaitState(value => value.ResourcesReleased);
                Expect(state.Running && PauseButton.IsEnabled && StopButton.IsEnabled &&
                    PlaybackStatus.Text.Contains("已停止并释放资源", StringComparison.Ordinal),
                    "covered WinUI window shows released status and keeps playback controls available");
                Invoke(PauseButton);
                await AwaitState(value => value.ManualPaused);
                coveragePresenter.Restore();
                await Task.Delay(1200);
                await AwaitState(value => value.ManualPaused && value.ResourcesReleased);
                Expect(PauseLabel.Text == "恢复", "manual pause survives returning from resource release");
                // Other applications may still cover the desktop during an interactive test.
                CoverageSelector.SelectedIndex = 0;
                await AwaitState(value => !value.PauseFullscreen && value.ManualPaused && value.ResourcesReleased);
                Invoke(PauseButton);
                await AwaitState(value => !value.ManualPaused && !value.ResourcesReleased &&
                    value.Status.StartsWith("正在播放", StringComparison.Ordinal));
                Expect(PauseLabel.Text == "暂停", "resume reloads video and updates actual WinUI state");
            }
            CoverageSelector.SelectedIndex = 1;
            await AwaitState(value => value.PauseFullscreen && !value.ReleaseOnCover);
            Expect(CoverageSelector.SelectedIndex == 1, "ComboBox switches resource release back to pause");
            CoverageSelector.SelectedIndex = 0;
            await AwaitState(value => !value.PauseFullscreen);
            Expect(CoverageSelector.SelectedIndex == 0, "ComboBox permits continued playback while covered");
            FitSelector.SelectedIndex = 1;
            await AwaitState(value => value.Fit == 1);
            Expect(FitSelector.SelectedIndex == 1, "ComboBox applies native fit mode");
            CoverageSelector.SelectedIndex = 2;
            await AwaitState(value => value.PauseFullscreen && value.ReleaseOnCover);
            Root.RequestedTheme = ElementTheme.Light;
            CoverageSelector.IsDropDownOpen = true;
            await Capture("settings-coverage-options.png");
            CoverageSelector.IsDropDownOpen = false;
            await Capture("settings-light.png");
            AppWindow.Resize(new Windows.Graphics.SizeInt32(860, 680));
            await Capture("settings-compact.png");
            Navigation.SelectedItem = Navigation.MenuItems[0];
            Invoke(StopButton);
            await AwaitState(value => !value.Running && value.Active.Length == 0);
            Expect(!PauseButton.IsEnabled && videos.Count == 1, "stop releases wallpaper and retains library entry");
            ApplyState(await core.SendAsync("remove", options.Video));
            Expect(videos.Count == 0 && EmptyState.Visibility == Visibility.Visible,
                "remove updates empty library and keeps original video");
            Expect(File.Exists(options.Video) && !state.Startup, "test preserves original video and does not enable startup");
            report.WriteLine("RESULT PASS");
        }
        catch (Exception error)
        {
            report.WriteLine($"FAIL {error}");
            report.WriteLine("RESULT FAIL");
            Environment.ExitCode = 1;
        }
        finally { SetCursorPos(savedCursor.X, savedCursor.Y); report.Flush(); core.QuitTestCore(); Close(); }
    }
    [StructLayout(LayoutKind.Sequential)] private struct CursorPosition { public int X; public int Y; }
    [DllImport("user32.dll")] private static extern bool GetCursorPos(out CursorPosition position);
    [DllImport("user32.dll")] private static extern bool SetCursorPos(int x, int y);
}
