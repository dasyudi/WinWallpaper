using System.Collections.ObjectModel;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Windowing;
using Windows.ApplicationModel.DataTransfer;
using Windows.Storage.Pickers;
using Windows.Graphics;

namespace Wallpaper.UI;

public sealed partial class MainWindow : Window
{
    private readonly CoreClient core;
    private readonly ObservableCollection<VideoItem> videos = [];
    private readonly DispatcherTimer timer = new() { Interval = TimeSpan.FromSeconds(1) };
    private CoreState state = new();
    private bool updating, refreshing, closing;
    private Task? thumbnailLoading;
    private string thumbnailPath = "";
    private const int DefaultWindowWidth = 1160, DefaultWindowHeight = 800;
    public string VersionLabel => $"{CoreClient.ExpectedVersion} · 本地视频壁纸";

    internal MainWindow(UiTestOptions? test = null)
    {
        InitializeComponent();
        ExtendsContentIntoTitleBar = true;
        SetTitleBar(TitleBar);
        Root.ActualThemeChanged += (_, _) => UpdateCaptionColors();
        UpdateCaptionColors();
        var area = DisplayArea.GetFromWindowId(AppWindow.Id, DisplayAreaFallback.Primary).WorkArea;
        var width = Math.Min(DefaultWindowWidth, area.Width - 48);
        var height = Math.Min(DefaultWindowHeight, area.Height - 48);
        AppWindow.MoveAndResize(new RectInt32(area.X + (area.Width - width) / 2, area.Y + (area.Height - height) / 2, width, height));
        if (AppWindow.Presenter is OverlappedPresenter presenter) presenter.IsMaximizable = true;
        core = new CoreClient(test?.DataDirectory);
        VideosGrid.ItemsSource = videos;
        timer.Tick += async (_, _) => await RefreshAsync();
        Root.Loaded += async (_, _) =>
        {
            if (test is not null) { Title = "WinWallpaper · 界面测试"; await RunUiTestsAsync(test); }
            else { await RefreshAsync(); if (!closing) timer.Start(); }
        };
        Closed += (_, _) => { closing = true; timer.Stop(); Application.Current.Exit(); };
    }

    private void UpdateCaptionColors()
    {
        var dark = Root.ActualTheme == ElementTheme.Dark;
        var foreground = dark ? Microsoft.UI.Colors.White : Microsoft.UI.Colors.Black;
        AppWindow.TitleBar.ButtonBackgroundColor = Microsoft.UI.Colors.Transparent;
        AppWindow.TitleBar.ButtonInactiveBackgroundColor = Microsoft.UI.Colors.Transparent;
        AppWindow.TitleBar.ButtonForegroundColor = foreground;
        AppWindow.TitleBar.ButtonInactiveForegroundColor = dark ? Microsoft.UI.Colors.DarkGray : Microsoft.UI.Colors.Gray;
        AppWindow.TitleBar.ButtonHoverForegroundColor = foreground;
        AppWindow.TitleBar.ButtonHoverBackgroundColor = dark ? Windows.UI.Color.FromArgb(32, 255, 255, 255) : Windows.UI.Color.FromArgb(24, 0, 0, 0);
    }

    private async Task RefreshAsync()
    {
        if (refreshing || closing) return;
        refreshing = true;
        try { ApplyState(await core.ReadAsync()); }
        catch (Exception error) { ShowError(error.Message); }
        finally { refreshing = false; }
    }

    private void ApplyState(CoreState next)
    {
        if (closing) return;
        state = next;
        updating = true;
        try
        {
            CurrentTitle.Text = string.IsNullOrEmpty(next.Active) ? "还没有设置壁纸" : Path.GetFileNameWithoutExtension(next.Active);
            PlaybackStatus.Text = next.Status;
            PauseButton.IsEnabled = StopButton.IsEnabled = next.Running;
            PauseLabel.Text = next.ManualPaused ? "恢复" : "暂停";
            PauseIcon.Glyph = next.ManualPaused ? "\uE768" : "\uE769";
            MuteToggle.IsOn = next.Muted;
            CoverageSelector.SelectedIndex = !next.PauseFullscreen ? 0 : next.ReleaseOnCover ? 2 : 1;
            StartupToggle.IsOn = next.Startup;
            FitSelector.SelectedIndex = Math.Clamp(next.Fit, 0, 2);
            ErrorBar.IsOpen = !string.IsNullOrEmpty(next.Error);
            ErrorBar.Message = next.Error;
            if (!videos.Select(item => item.Path).SequenceEqual(next.Videos, StringComparer.OrdinalIgnoreCase))
            {
                var existing = videos.ToDictionary(item => item.Path, StringComparer.OrdinalIgnoreCase);
                videos.Clear();
                foreach (var path in next.Videos)
                {
                    var item = existing.GetValueOrDefault(path) ?? new VideoItem(path);
                    videos.Add(item);
                }
                _ = LoadThumbnailsAsync();
            }
            foreach (var item in videos) item.SetActive(string.Equals(item.Path, next.Active, StringComparison.OrdinalIgnoreCase));
            VideoCount.Text = $"{videos.Count} 个视频";
            EmptyState.Visibility = videos.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
            if (thumbnailPath != next.Active)
            {
                thumbnailPath = next.Active;
                CurrentThumbnail.Source = null;
                CurrentPlaceholder.Visibility = Visibility.Visible;
                _ = UpdateCurrentThumbnailAsync();
            }
        }
        finally { updating = false; }
    }

    private Task LoadThumbnailsAsync() => thumbnailLoading ??= LoadLibraryThumbnailsAsync();

    private async Task LoadLibraryThumbnailsAsync()
    {
        // Yield before assigning thumbnailLoading so synchronous completion cannot leave a stale task.
        await Task.Yield();
        var loaded = new HashSet<VideoItem>();
        try
        {
            while (!closing && videos.FirstOrDefault(item => !loaded.Contains(item)) is { } item)
            {
                loaded.Add(item);
                await item.LoadThumbnailAsync();
            }
            if (!closing) await UpdateCurrentThumbnailAsync();
        }
        finally { thumbnailLoading = null; }
    }
    private async Task UpdateCurrentThumbnailAsync()
    {
        var path = thumbnailPath;
        var item = videos.FirstOrDefault(video => string.Equals(video.Path, path, StringComparison.OrdinalIgnoreCase));
        if (item is null) return;
        if (item.Thumbnail is null) await item.LoadThumbnailAsync();
        if (closing || path != thumbnailPath) return;
        CurrentThumbnail.Source = item.Thumbnail;
        CurrentPlaceholder.Visibility = item.Thumbnail is null ? Visibility.Visible : Visibility.Collapsed;
    }

    private async Task SendAsync(string command, params string[] arguments)
    {
        try { ApplyState(await core.SendAsync(command, arguments)); }
        catch (CoreCommandException error) { ApplyState(error.State); ShowError(error.Message); }
        catch (Exception error) { ShowError(error.Message); }
    }
    private void ShowError(string message) { if (!closing) { ErrorBar.Message = message; ErrorBar.IsOpen = true; } }

    private async void Import_Click(object sender, RoutedEventArgs args)
    {
        try
        {
            var picker = new FileOpenPicker();
            WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(this));
            foreach (var type in new[] { ".mp4", ".m4v", ".mov", ".mkv", ".wmv", ".avi", ".webm" }) picker.FileTypeFilter.Add(type);
            var files = await picker.PickMultipleFilesAsync();
            if (files.Count > 0) await SendAsync("import", files.Select(file => file.Path).ToArray());
        }
        catch (Exception error) { ShowError(error.Message); }
    }
    private void Library_DragOver(object sender, DragEventArgs args)
    {
        if (!args.DataView.Contains(StandardDataFormats.StorageItems)) return;
        args.AcceptedOperation = DataPackageOperation.Copy;
        args.DragUIOverride.Caption = "导入并应用为壁纸";
    }
    private async void Library_Drop(object sender, DragEventArgs args)
    {
        try
        {
            if (!args.DataView.Contains(StandardDataFormats.StorageItems)) return;
            var items = await args.DataView.GetStorageItemsAsync();
            await SendAsync("import", items.OfType<Windows.Storage.StorageFile>().Select(item => item.Path).ToArray());
        }
        catch (Exception error) { ShowError(error.Message); }
    }
    private async void Video_Click(object sender, ItemClickEventArgs args) { if (args.ClickedItem is VideoItem item) await SendAsync("apply", item.Path); }
    private async void ApplyItem_Click(object sender, RoutedEventArgs args) { if (sender is MenuFlyoutItem { Tag: string path }) await SendAsync("apply", path); }
    private async void RemoveItem_Click(object sender, RoutedEventArgs args) { if (sender is MenuFlyoutItem { Tag: string path }) await SendAsync("remove", path); }
    private async void Pause_Click(object sender, RoutedEventArgs args) => await SendAsync(state.ManualPaused ? "resume" : "pause");
    private async void Stop_Click(object sender, RoutedEventArgs args) => await SendAsync("stop");
    private async void Mute_Toggled(object sender, RoutedEventArgs args) { if (!updating) await SendAsync("mute", MuteToggle.IsOn ? "1" : "0"); }
    private async void Coverage_SelectionChanged(object sender, SelectionChangedEventArgs args) { if (!updating && CoverageSelector.SelectedIndex >= 0) await SendAsync("coverage", CoverageSelector.SelectedIndex.ToString()); }
    private async void Startup_Toggled(object sender, RoutedEventArgs args) { if (!updating) await SendAsync("startup", StartupToggle.IsOn ? "1" : "0"); }
    private async void Fit_SelectionChanged(object sender, SelectionChangedEventArgs args) { if (!updating && FitSelector.SelectedIndex >= 0) await SendAsync("fit", FitSelector.SelectedIndex.ToString()); }
    private void Navigation_SelectionChanged(NavigationView sender, NavigationViewSelectionChangedEventArgs args)
    {
        if (LibraryPage is null) return;
        var page = (args.SelectedItem as NavigationViewItem)?.Tag?.ToString() ?? "library";
        LibraryPage.Visibility = page == "library" ? Visibility.Visible : Visibility.Collapsed;
        PlaybackPage.Visibility = page == "playback" ? Visibility.Visible : Visibility.Collapsed;
        PageHeading.Visibility = page == "playback" ? Visibility.Visible : Visibility.Collapsed;
        ImportButton.Visibility = page == "library" ? Visibility.Visible : Visibility.Collapsed;
    }
}
