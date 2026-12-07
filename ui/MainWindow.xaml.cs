using System.Collections.ObjectModel;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Windowing;
using Windows.ApplicationModel.DataTransfer;
using Windows.Storage;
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
    private bool showingCoreError, errorVideoMissing;
    private string errorVideo = "";
    private readonly ThumbnailWorkQueue thumbnailWork = new(2);
    private readonly CancellationTokenSource thumbnailLifetime = new();
    private string thumbnailPath = "";
    private static readonly string[] VideoExtensions = [".mp4", ".m4v", ".mov", ".mkv", ".wmv", ".avi", ".webm"];
    private const int DefaultWindowWidth = 1160, DefaultWindowHeight = 800;
    public string VersionLabel => $"{CoreClient.ExpectedVersion} · 本地视频壁纸";

    internal MainWindow(UiTestOptions? test = null)
    {
        InitializeComponent();
        AppWindow.SetIcon(Path.Combine(AppContext.BaseDirectory, "WinWallpaper.ico"));
        Root.AddHandler(UIElement.DragOverEvent, new DragEventHandler(Window_DragOver), handledEventsToo: true);
        Root.AddHandler(UIElement.DropEvent, new DragEventHandler(Window_Drop), handledEventsToo: true);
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
        if (test?.PackageOnly != true) Root.Loaded += async (_, _) =>
        {
            if (test is not null) { Title = "WinWallpaper · 界面测试"; await RunUiTestsAsync(test); }
            else { await RefreshAsync(); if (!closing) timer.Start(); }
        };
        Closed += (_, _) => { closing = true; timer.Stop(); thumbnailLifetime.Cancel(); Application.Current.Exit(); };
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
        var previous = state;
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
            StartupDescription.Text = next.StartupNeedsUpdate
                ? "现有启动项未指向当前版本，请更新，或关闭开机启动。"
                : "登录 Windows 后，在托盘中恢复壁纸";
            StartupUpdateButton.Visibility = next.StartupNeedsUpdate ? Visibility.Visible : Visibility.Collapsed;
            FitSelector.SelectedIndex = Math.Clamp(next.Fit, 0, 2);
            if (next.Error != previous.Error || next.ErrorVideo != previous.ErrorVideo || next.ErrorVideoMissing != previous.ErrorVideoMissing)
            {
                if (next.Error.Length > 0) ShowCoreError(next);
                else if (showingCoreError) ErrorBar.IsOpen = false;
            }
            if (!videos.Select(item => item.Path).SequenceEqual(next.Videos, StringComparer.OrdinalIgnoreCase))
            {
                var selected = VideosGrid.SelectedItem as VideoItem;
                var existing = videos.ToDictionary(item => item.Path, StringComparer.OrdinalIgnoreCase);
                videos.Clear();
                foreach (var path in next.Videos)
                {
                    var item = existing.GetValueOrDefault(path) ?? new VideoItem(path);
                    videos.Add(item);
                }
                if (selected is not null && videos.Contains(selected)) VideosGrid.SelectedItem = selected;
            }
            UpdateApplyButton();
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

    private async Task LoadThumbnailsAsync()
    {
        await Task.Yield();
        if (closing || LibraryPage.Visibility != Visibility.Visible) return;
        VideosGrid.UpdateLayout();
        if (VideosGrid.ItemsPanelRoot is not ItemsWrapGrid panel || panel.FirstVisibleIndex < 0) return;
        var pending = new List<Task>();
        for (var index = panel.FirstVisibleIndex; index <= panel.LastVisibleIndex && index < videos.Count; ++index)
        {
            if (VideosGrid.ContainerFromIndex(index) is SelectorItem container)
                pending.Add(LoadItemThumbnailAsync(videos[index], container));
        }
        await Task.WhenAll(pending);
    }

    private void VideosGrid_Loaded(object sender, RoutedEventArgs args) => _ = LoadThumbnailsAsync();

    private void VideosGrid_ContainerContentChanging(ListViewBase sender, ContainerContentChangingEventArgs args)
    {
        if (closing || args.InRecycleQueue || args.Item is not VideoItem item) return;
        if (args.Phase == 0) args.RegisterUpdateCallback(1, VideosGrid_ContainerContentChanging);
        else _ = LoadItemThumbnailAsync(item, args.ItemContainer);
    }

    private async Task LoadItemThumbnailAsync(VideoItem item, SelectorItem? container = null, bool force = false)
    {
        try
        {
            await thumbnailWork.RunAsync(token => item.LoadThumbnailAsync(token, force), thumbnailLifetime.Token,
                () => !closing && videos.Contains(item) && (container is null ||
                    LibraryPage.Visibility == Visibility.Visible && ReferenceEquals(container.Content, item)));
            if (closing || !string.Equals(item.Path, thumbnailPath, StringComparison.OrdinalIgnoreCase)) return;
            CurrentThumbnail.Source = item.Thumbnail;
            CurrentPlaceholder.Visibility = item.Thumbnail is null ? Visibility.Visible : Visibility.Collapsed;
        }
        catch (OperationCanceledException) when (thumbnailLifetime.IsCancellationRequested) { }
        catch (Exception error) { ShowError(error.Message); }
    }
    private async Task UpdateCurrentThumbnailAsync()
    {
        var path = thumbnailPath;
        var item = videos.FirstOrDefault(video => string.Equals(video.Path, path, StringComparison.OrdinalIgnoreCase));
        if (item is null) return;
        await LoadItemThumbnailAsync(item);
    }

    private async Task SendAsync(string command, params string[] arguments)
    {
        try { ApplyState(await core.SendAsync(command, arguments)); }
        catch (CoreCommandException error) { ApplyState(error.State); ShowCoreError(error.State, error.Message); }
        catch (Exception error) { ShowError(error.Message); }
    }
    private void ShowCoreError(CoreState next, string? message = null) =>
        ShowError(message ?? next.Error, next.ErrorVideo, next.ErrorVideoMissing, fromCore: true);

    private void ShowError(string message, string video = "", bool missing = false, bool fromCore = false)
    {
        if (closing) return;
        showingCoreError = fromCore;
        errorVideo = video;
        errorVideoMissing = missing;
        ErrorBar.Title = video.Length == 0 ? "" : Path.GetFileName(video);
        ErrorBar.Message = message;
        ErrorActionButton.Visibility = video.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
        ErrorActionButton.Content = missing ? "重新定位" : "查看文件信息";
        ErrorBar.IsOpen = true;
    }

    private FileOpenPicker CreateVideoPicker()
    {
        var picker = new FileOpenPicker();
        WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(this));
        foreach (var type in VideoExtensions) picker.FileTypeFilter.Add(type);
        return picker;
    }

    private async void ErrorAction_Click(object sender, RoutedEventArgs args)
    {
        var video = errorVideo;
        var missing = errorVideoMissing;
        ErrorActionButton.IsEnabled = false;
        try
        {
            if (missing)
            {
                var replacement = await CreateVideoPicker().PickSingleFileAsync();
                if (!closing && replacement is not null)
                {
                    if (string.IsNullOrEmpty(replacement.Path)) ShowError("选定的文件不可用，请重新选择。", video, missing);
                    else await SendAsync("relocate", video, replacement.Path);
                }
            }
            else
            {
                var details = $"路径：{video}\n文件格式：{Path.GetExtension(video).TrimStart('.').ToUpperInvariant()}";
                try
                {
                    var file = await StorageFile.GetFileFromPathAsync(video);
                    var properties = await file.Properties.GetVideoPropertiesAsync();
                    if (properties.Width > 0 && properties.Height > 0) details += $"\n画面尺寸：{properties.Width} × {properties.Height}";
                    if (properties.Duration > TimeSpan.Zero) details += $"\n时长：{properties.Duration:g}";
                }
                catch (Exception) { /* Windows may be unable to read properties of an invalid video. */ }
                if (closing) return;
                await new ContentDialog
                {
                    XamlRoot = Root.XamlRoot,
                    Title = Path.GetFileName(video),
                    Content = new TextBlock { Text = details, TextWrapping = TextWrapping.Wrap, IsTextSelectionEnabled = true },
                    CloseButtonText = "关闭"
                }.ShowAsync();
            }
        }
        catch (Exception error) { ShowError(error.Message, video, missing); }
        finally { ErrorActionButton.IsEnabled = true; }
    }

    private async void Import_Click(object sender, RoutedEventArgs args)
    {
        try
        {
            var files = await CreateVideoPicker().PickMultipleFilesAsync();
            if (!closing && files.Count > 0) await ImportAsync(SelectImportPaths(files));
        }
        catch (Exception error) { ShowError(error.Message); }
    }
    private void Window_DragOver(object sender, DragEventArgs args)
    {
        if (!args.DataView.Contains(StandardDataFormats.StorageItems)) return;
        args.AcceptedOperation = DataPackageOperation.Copy;
        args.DragUIOverride.Caption = "导入视频";
        args.Handled = true;
    }

    private async void Window_Drop(object sender, DragEventArgs args)
    {
        if (!args.DataView.Contains(StandardDataFormats.StorageItems)) return;
        args.Handled = true;
        args.AcceptedOperation = DataPackageOperation.None;
        var deferral = args.GetDeferral();
        ImportSelection selection;
        try
        {
            selection = SelectImportPaths(await args.DataView.GetStorageItemsAsync());
            if (closing) return;
            if (selection.Paths.Length > 0) args.AcceptedOperation = DataPackageOperation.Copy;
        }
        catch (Exception error)
        {
            ShowError(error.Message);
            return;
        }
        finally { deferral.Complete(); }
        await ImportAsync(selection);
    }

    private sealed record ImportSelection(string[] Paths, int Folders, int Unsupported, int Unavailable, int OverLimit);

    private static ImportSelection SelectImportPaths(IEnumerable<IStorageItem> items)
    {
        var paths = new List<string>();
        int folders = 0, unsupported = 0, unavailable = 0, overLimit = 0;
        foreach (var item in items)
        {
            if (item.IsOfType(StorageItemTypes.Folder)) ++folders;
            else if (item is not StorageFile file || !VideoExtensions.Contains(file.FileType, StringComparer.OrdinalIgnoreCase)) ++unsupported;
            else if (string.IsNullOrEmpty(file.Path) || !Path.IsPathFullyQualified(file.Path) || file.Path.Length > 32767 ||
                file.Path.Any(char.IsControl)) ++unavailable;
            else if (paths.Count == CoreClient.MaxVideos) ++overLimit;
            else paths.Add(file.Path);
        }
        return new(paths.ToArray(), folders, unsupported, unavailable, overLimit);
    }

    private async Task ImportAsync(ImportSelection selection)
    {
        try
        {
            var report = new ImportReport();
            if (selection.Paths.Length > 0)
            {
                var next = await core.SendAsync("import", selection.Paths);
                ApplyState(next);
                report = next.Import;
            }
            if (closing) return;
            var reasons = new List<string>();
            var skipped = 0;
            void AddReason(string label, int count)
            {
                if (count == 0) return;
                skipped += count;
                reasons.Add($"{label} {count} 个");
            }
            AddReason("文件夹", selection.Folders);
            AddReason("格式不支持或路径无效", selection.Unsupported + report.Invalid);
            AddReason("文件不可用", selection.Unavailable + report.Unavailable);
            AddReason("已在视频库中", report.Duplicate);
            AddReason("视频库已满", report.Full);
            AddReason("超过单批 100 个视频的上限", selection.OverLimit);
            ImportBar.Title = skipped == 0 ? $"已导入 {report.Added} 个视频" : $"已导入 {report.Added} 个，跳过 {skipped} 个";
            ImportBar.Message = string.Join("，", reasons);
            ImportBar.Severity = skipped == 0 ? InfoBarSeverity.Success : InfoBarSeverity.Warning;
            ImportBar.IsOpen = true;
        }
        catch (CoreCommandException error) { ApplyState(error.State); ShowCoreError(error.State, error.Message); }
        catch (Exception error) { ShowError(error.Message); }
    }

    private void UpdateApplyButton()
    {
        ApplySelectedButton.IsEnabled = VideosGrid.SelectedItem is VideoItem video &&
            !string.Equals(video.Path, state.PendingVideo, StringComparison.OrdinalIgnoreCase);
    }
    private void Video_SelectionChanged(object sender, SelectionChangedEventArgs args) => UpdateApplyButton();
    private async void ApplySelected_Click(object sender, RoutedEventArgs args) { if (VideosGrid.SelectedItem is VideoItem item) await SendAsync("apply", item.Path); }
    private async void ApplyItem_Click(object sender, RoutedEventArgs args) { if (sender is MenuFlyoutItem { Tag: string path }) await SendAsync("apply", path); }
    private async void RemoveItem_Click(object sender, RoutedEventArgs args) { if (sender is MenuFlyoutItem { Tag: string path }) await SendAsync("remove", path); }
    private async void RefreshThumbnail_Click(object sender, RoutedEventArgs args)
    {
        if (sender is MenuFlyoutItem { Tag: string path } &&
            videos.FirstOrDefault(item => string.Equals(item.Path, path, StringComparison.OrdinalIgnoreCase)) is { } item)
            await LoadItemThumbnailAsync(item, force: true);
    }
    private async void Pause_Click(object sender, RoutedEventArgs args) => await SendAsync(state.ManualPaused ? "resume" : "pause");
    private async void Stop_Click(object sender, RoutedEventArgs args) => await SendAsync("stop");
    private async void Mute_Toggled(object sender, RoutedEventArgs args) { if (!updating) await SendAsync("mute", MuteToggle.IsOn ? "1" : "0"); }
    private async void Coverage_SelectionChanged(object sender, SelectionChangedEventArgs args) { if (!updating && CoverageSelector.SelectedIndex >= 0) await SendAsync("coverage", CoverageSelector.SelectedIndex.ToString()); }
    private async void Startup_Toggled(object sender, RoutedEventArgs args) { if (!updating) await SendAsync("startup", StartupToggle.IsOn ? "1" : "0"); }
    private async void StartupUpdate_Click(object sender, RoutedEventArgs args)
    {
        StartupUpdateButton.IsEnabled = false;
        try { await SendAsync("startup", "1"); }
        finally { if (!closing) StartupUpdateButton.IsEnabled = true; }
    }
    private async void Fit_SelectionChanged(object sender, SelectionChangedEventArgs args) { if (!updating && FitSelector.SelectedIndex >= 0) await SendAsync("fit", FitSelector.SelectedIndex.ToString()); }
    private void Navigation_SelectionChanged(NavigationView sender, NavigationViewSelectionChangedEventArgs args)
    {
        if (LibraryPage is null) return;
        var page = (args.SelectedItem as NavigationViewItem)?.Tag?.ToString() ?? "library";
        LibraryPage.Visibility = page == "library" ? Visibility.Visible : Visibility.Collapsed;
        PlaybackPage.Visibility = page == "playback" ? Visibility.Visible : Visibility.Collapsed;
        PageHeading.Visibility = page == "playback" ? Visibility.Visible : Visibility.Collapsed;
        LibraryActions.Visibility = page == "library" ? Visibility.Visible : Visibility.Collapsed;
        if (page == "library") _ = LoadThumbnailsAsync();
    }
}
