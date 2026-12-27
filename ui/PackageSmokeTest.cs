using System.Runtime.InteropServices;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Windows.ApplicationModel.DataTransfer;
using Windows.Storage;
using Windows.Storage.Pickers;

namespace Wallpaper.UI;

public sealed partial class MainWindow
{
    internal async Task RunPackageCheckAsync(UiTestOptions options)
    {
        Directory.CreateDirectory(options.ReportDirectory);
        using var report = new StreamWriter(Path.Combine(options.ReportDirectory, "package-ui-test.txt"));
        void Expect(bool condition, string label)
        {
            report.WriteLine($"{(condition ? "PASS" : "FAIL")} {label}");
            report.Flush();
            if (!condition) throw new InvalidOperationException(label);
        }
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(15));
        try
        {
            var handle = WinRT.Interop.WindowNative.GetWindowHandle(this);
            Expect(!IsWindowVisible(handle), "management window remains hidden");
            Expect(SystemBackdrop is Microsoft.UI.Xaml.Media.MicaBackdrop && Navigation is NavigationView,
                "application XAML, official controls and Mica initialize");
            Expect(Root.KeyboardAcceleratorPlacementMode == Microsoft.UI.Xaml.Input.KeyboardAcceleratorPlacementMode.Hidden,
                "root keyboard accelerators hide the automatic window-wide Ctrl+F tooltip");
            foreach (var theme in new[] { ElementTheme.Light, ElementTheme.Dark })
            {
                Root.RequestedTheme = theme;
                Navigation.ApplyTemplate();
                ImportButton.ApplyTemplate();
                CoverageSelector.ApplyTemplate();
                BatteryPolicySelector.ApplyTemplate();
                SlideshowIntervalSelector.ApplyTemplate();
                SlideshowModeSelector.ApplyTemplate();
                SlideshowScopeSelector.ApplyTemplate();
                MuteOtherAudioToggle.ApplyTemplate();
                StartupToggle.ApplyTemplate();
                Expect(Root.Resources["SettingsCard"] is Style, $"settings styles resolve in {theme} theme");
            }
            Expect(App.ResourceFailureCount == 0, "all XAML theme resources including accent DropDownButton resolve without failures");
            Expect(Root.Children.Contains(DropOverlay) && Grid.GetRow(DropOverlay) == 1,
                "drop overlay covers the full window body including the navigation pane");
            var (colsMin, widthMin) = CalculateWallpaperGridMetrics(548);
            var (colsDefault, widthDefault) = CalculateWallpaperGridMetrics(948);
            var (colsWide, widthWide) = CalculateWallpaperGridMetrics(1708);
            Expect(colsMin == 2 && colsDefault == 4 && colsWide == 7 &&
                colsMin * widthMin - 12 <= 548 && colsDefault * widthDefault - 12 <= 948 && colsWide * widthWide - 12 <= 1708 &&
                colsDefault * widthDefault - 12 >= 940,
                "responsive wallpaper grid fills viewport widths cleanly without overflow or trailing gap");
            Expect(ShouldUseCompactCurrentCard(640, false) && ShouldUseCompactCurrentCard(680, true) &&
                !ShouldUseCompactCurrentCard(680, false) && !ShouldUseCompactCurrentCard(710, true),
                "current wallpaper card uses hysteresis when switching between compact and wide layouts");
            Expect(ShouldDeferVolumeCommit(pointerDown: true, currentMuted: true, currentVolume: 100, targetVolume: 50) &&
                ShouldDeferVolumeCommit(pointerDown: true, currentMuted: false, currentVolume: 50, targetVolume: 0) &&
                !ShouldDeferVolumeCommit(pointerDown: true, currentMuted: false, currentVolume: 50, targetVolume: 30) &&
                !ShouldDeferVolumeCommit(pointerDown: false, currentMuted: true, currentVolume: 100, targetVolume: 50),
                "volume slider defers audio-pipeline boundary rebuilds until release while allowing live in-place gain drag");
            var destinations = Navigation.MenuItems.Cast<NavigationViewItem>().ToArray();
            Expect(destinations.Length == 2 && destinations.Select(destination => destination.Content as string).SequenceEqual(["壁纸", "设置"]) &&
                Navigation.CompactModeThresholdWidth == 0 && Navigation.ExpandedModeThresholdWidth == 0 &&
                destinations.All(destination => destination.Icon is null &&
                    destination.ContentTemplate.LoadContent() is StackPanel { Orientation: Orientation.Vertical, HorizontalAlignment: HorizontalAlignment.Center } content &&
                    content.Children.Count == 2 && content.Children[0] is SymbolIcon { HorizontalAlignment: HorizontalAlignment.Center } &&
                    content.Children[1] is TextBlock { TextAlignment: TextAlignment.Center, HorizontalAlignment: HorizontalAlignment.Center }),
                "navigation exposes two short labels, never collapses, and centers the icon above the text");
            Navigation.SelectedItem = destinations[1];
            Expect(PlaybackPage.Visibility == Visibility.Visible && LibraryPage.Visibility == Visibility.Collapsed &&
                WallpaperSearch.Visibility == Visibility.Collapsed, "settings navigation hides the library search");
            Navigation.SelectedItem = destinations[0];
            Expect(LibraryPage.Visibility == Visibility.Visible && PlaybackPage.Visibility == Visibility.Collapsed &&
                WallpaperSearch.Visibility == Visibility.Visible, "wallpaper navigation shows the library search");
            var png = await StorageFile.GetFileFromPathAsync(Path.Combine(AppContext.BaseDirectory, "WinWallpaper.png"));
            using (var stream = await png.OpenReadAsync())
            {
                var image = new BitmapImage();
                await image.SetSourceAsync(stream);
                Expect(image.PixelWidth == 512 && image.PixelHeight == 512, "published title-bar avatar decodes");
            }
            var picker = new FileOpenPicker();
            picker.FileTypeFilter.Add(".mp4");
            WinRT.Interop.InitializeWithWindow.Initialize(picker, handle);
            Expect(picker.FileTypeFilter.Contains(".mp4"), "Windows file picker initializes without opening a dialog");
            var file = await StorageFile.GetFileFromPathAsync(options.Video);
            var data = new DataPackage();
            data.SetStorageItems([file]);
            Expect((await data.GetView().GetStorageItemsAsync()).Count == 1, "drag-and-drop storage data round trip");
            var item = new VideoItem(options.Video);
            await item.LoadThumbnailAsync(timeout.Token);
            Expect(item.Thumbnail is not null, "Windows video properties and thumbnail extraction work");
            ApplyState(new CoreState { Version = CoreClient.ExpectedVersion, Videos = [options.Video], Startup = true, StartupNeedsUpdate = true });
            Expect(videos.Count == 1 && StartupToggle.IsOn && StartupUpdateButton.Visibility == Visibility.Visible,
                "outdated startup stays on and offers an explicit update action");
            ApplyState(new CoreState { Version = CoreClient.ExpectedVersion, Videos = [options.Video], Startup = true });
            Expect(StartupToggle.IsOn && StartupUpdateButton.Visibility == Visibility.Collapsed,
                "current startup registration needs no update action");
            Expect(VideoItem.FormatFileSize(512) == "512 B" && VideoItem.FormatFileSize(2048) == "2 KB" &&
                VideoItem.FormatFileSize(5 * 1024 * 1024) == "5 MB", "file sizes avoid displaying 0 MB for small images");
            var alternate = Path.Combine(options.ReportDirectory, "other-wallpaper.mp4");
            ApplyState(new CoreState { Videos = [options.Video, alternate], VideoSettings = [new(), new() { Fit = 2, Muted = false, Volume = 50, Speed = 150 }] });
            var firstMenu = CreateWallpaperMenu(videos[0]);
            var secondMenu = CreateWallpaperMenu(videos[1]);
            var firstModes = ((MenuFlyoutSubItem)firstMenu.Items[2]).Items.Cast<RadioMenuFlyoutItem>().ToArray();
            var secondModes = ((MenuFlyoutSubItem)secondMenu.Items[2]).Items.Cast<RadioMenuFlyoutItem>().ToArray();
            Expect(firstModes.Length == 3 && firstModes[0].IsChecked && secondModes[2].IsChecked &&
                firstModes[0].GroupName != secondModes[0].GroupName, "wallpaper fit menu choices are independent radio groups");
            Expect(((ToggleMenuFlyoutItem)firstMenu.Items[3]).IsChecked && !((ToggleMenuFlyoutItem)secondMenu.Items[3]).IsChecked,
                "each wallpaper context menu shows its own mute preference");
            var firstVolume = (MenuFlyoutSubItem)firstMenu.Items[4];
            var secondVolume = (MenuFlyoutSubItem)secondMenu.Items[4];
            Expect(firstVolume.Text == "音量（100%）" && secondVolume.Text == "音量（50%）" &&
                ((RadioMenuFlyoutItem)firstVolume.Items[0]).IsChecked &&
                ((RadioMenuFlyoutItem)secondVolume.Items[2]).IsChecked,
                "each video context menu shows its own volume submenu and preset check");
            var firstSpeed = (MenuFlyoutSubItem)firstMenu.Items[5];
            var secondSpeed = (MenuFlyoutSubItem)secondMenu.Items[5];
            Expect(firstSpeed.Text == "播放倍速（1.0×）" && secondSpeed.Text == "播放倍速（1.5×）" &&
                ((RadioMenuFlyoutItem)firstSpeed.Items[2]).IsChecked &&
                ((RadioMenuFlyoutItem)secondSpeed.Items[4]).IsChecked,
                "each video context menu shows its own playback speed submenu and preset check");
            Expect(videos[1].AudioIndicatorVisibility == Visibility.Visible && videos[1].AudioIndicatorText == "50%" &&
                videos[1].AudioIndicatorTextVisibility == Visibility.Visible &&
                videos[0].AudioIndicatorVisibility == Visibility.Collapsed && videos[1].Details.Contains("拉伸") &&
                videos[1].Details.Contains("1.5×"),
                "cards surface non-default audio, fit and speed states");
            var fullVolumeItem = new VideoItem(options.Video);
            fullVolumeItem.SetPreferences(new WallpaperPreferences { Muted = false, Volume = 100 });
            Expect(fullVolumeItem.AudioIndicatorVisibility == Visibility.Visible &&
                fullVolumeItem.AudioIndicatorTextVisibility == Visibility.Collapsed,
                "100% volume badge hides empty text so the speaker icon stays centered");
            Expect(secondModes.All(choice => choice.Tag as string == alternate) &&
                ((ToggleMenuFlyoutItem)secondMenu.Items[3]).Tag as string == alternate &&
                secondVolume.Tag as string == alternate &&
                secondSpeed.Tag as string == alternate,
                "editing an inactive wallpaper targets its own path");
            Expect(secondMenu.Items.OfType<MenuFlyoutItem>().Any(menuItem => menuItem.Text == "重新定位…"),
                "missing wallpapers expose relocate directly in their context menu");
            foreach (var theme in new[] { ElementTheme.Light, ElementTheme.Dark })
                CheckWallpaperMenuLayout(firstMenu, theme, Expect);
            var imageItem = new VideoItem(png.Path);
            await imageItem.LoadThumbnailAsync(timeout.Token);
            Expect(imageItem.IsImage && imageItem.Thumbnail is not null, "PNG wallpaper uses image thumbnails");
            var mixed = SelectImportPaths([png, file]);
            Expect(mixed.Paths.Length == 2, "a single import can contain images and videos");
            ApplyState(new CoreState
            {
                Videos = [options.Video, png.Path], VideoSettings = [new(), new() { Fit = 1 }],
                Active = png.Path, Running = true
            });
            Expect(images.Count == 1 && videos.Count == 1 && images[0].Fit == 1 &&
                PauseButton.Visibility == Visibility.Collapsed && CurrentVolumePanel.Visibility == Visibility.Collapsed && StopButton.IsEnabled &&
                CreateWallpaperMenu(images[0]).Items.All(menuItem => menuItem is not ToggleMenuFlyoutItem) &&
                CreateWallpaperMenu(images[0]).Items.All(menuItem => menuItem is not MenuFlyoutSubItem sub ||
                    (!sub.Text.StartsWith("音量", StringComparison.Ordinal) && !sub.Text.StartsWith("播放倍速", StringComparison.Ordinal))),
                "static wallpapers have a separate library and can be unapplied without showing playback, volume or speed controls");
            var searchVideo = Path.Combine(options.ReportDirectory, "folder-only-token", "WinWallpaper 岩石.mp4");
            var searchState = state with { Videos = [options.Video, png.Path, searchVideo], VideoSettings = [new(), new() { Fit = 1 }, new()] };
            ApplyState(searchState);
            var activeImage = images[0];
            VideosGrid.SelectedItem = videos[0];
            async Task ChangeSearchAsync(string text)
            {
                var changed = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
                void OnChanged(AutoSuggestBox sender, AutoSuggestBoxTextChangedEventArgs args) => changed.TrySetResult();
                WallpaperSearch.TextChanged += OnChanged;
                try
                {
                    WallpaperSearch.Text = text;
                    await changed.Task.WaitAsync(TimeSpan.FromSeconds(2));
                }
                finally { WallpaperSearch.TextChanged -= OnChanged; }
            }
            await ChangeSearchAsync("  WINWALLPAPER  ");
            Expect(images.Count == 1 && ReferenceEquals(images[0], activeImage) &&
                videos.Count == 1 && videos[0].Path == searchVideo && VideoCount.Text == "1 / 2 个视频" &&
                SelectedWallpaper is null && !ApplySelectedButton.IsEnabled,
                "one case-insensitive partial filename search filters both sections and shows match totals");
            ImagesGrid.SelectedItem = activeImage;
            await ChangeSearchAsync(".PNG");
            Expect(ReferenceEquals(SelectedWallpaper, activeImage) && ApplySelectedButton.IsEnabled &&
                videos.Count == 0 && EmptyState.Visibility == Visibility.Visible && EmptyState.Text == "没有匹配的视频",
                "file extensions are searchable and a matching selection stays available");
            await ChangeSearchAsync("folder-only-token");
            Expect(images.Count == 0 && videos.Count == 0 && ImagesEmptyState.Text == "没有匹配的图片" &&
                EmptyState.Text == "没有匹配的视频" && ReferenceEquals(FindItem(png.Path), activeImage) &&
                state.Active == png.Path && StopButton.IsEnabled,
                "directory names do not match and a hidden active wallpaper remains available");
            await LoadItemThumbnailAsync(activeImage);
            Expect(CurrentThumbnail.Source is not null, "the current wallpaper preview loads while its card is filtered out");
            var newMatch = Path.Combine(options.ReportDirectory, "folder-only-token 海边.jpg");
            ApplyState(searchState with
            {
                Videos = [options.Video, png.Path, searchVideo, newMatch],
                VideoSettings = [.. searchState.VideoSettings, new()]
            });
            Expect(images.Count == 1 && images[0].Path == newMatch && videos.Count == 0,
                "a library update reapplies the current search");
            await ChangeSearchAsync("");
            Expect(images.Count == 2 && videos.Count == 2 && ReferenceEquals(images[0], activeImage),
                "clearing search restores all cards and reuses their data");
            var original = searchState with { ManualPaused = true };
            ApplyState(original);
            var nextVideo = FindItem(options.Video)!;
            var pending = original with { PendingVideo = options.Video, Status = "正在验证所选壁纸…" };
            ApplyState(pending);
            await LoadItemThumbnailAsync(nextVideo);
            await LoadItemThumbnailAsync(activeImage);
            Expect(CurrentTitle.Text == nextVideo.Name && thumbnailPath == nextVideo.Path &&
                nextVideo.Thumbnail is not null && ReferenceEquals(CurrentThumbnail.Source, nextVideo.Thumbnail) &&
                PauseLabel.Text == "恢复" && state.Active == original.Active &&
                activeImage.BadgeText == "正在使用" && nextVideo.BadgeText == "正在应用" &&
                ResolvePollInterval(pending) < ResolvePollInterval(original),
                "a paused switch immediately shows the new video's title, badges, and accelerates status polling");
            ApplyState(original);
            ApplyState(pending with { ManualPaused = false });
            await LoadItemThumbnailAsync(nextVideo);
            Expect(CurrentTitle.Text == nextVideo.Name && ReferenceEquals(CurrentThumbnail.Source, nextVideo.Thumbnail),
                "coverage pause also shows the requested wallpaper");
            ApplyState(original);
            var queued = pending with { ResourcesReleased = true, ReleaseOnCover = true, ManualPaused = false,
                Status = "已停止并释放资源 · 主屏被窗口覆盖" };
            ApplyState(queued);
            await LoadItemThumbnailAsync(nextVideo);
            Expect(CurrentTitle.Text == nextVideo.Name && ReferenceEquals(CurrentThumbnail.Source, nextVideo.Thumbnail) &&
                PlaybackStatus.Text.StartsWith("等待应用", StringComparison.Ordinal) &&
                nextVideo.BadgeVisibility == Visibility.Visible && nextVideo.BadgeText == "等待应用" &&
                ResolvePollInterval(queued) == ResolvePollInterval(original),
                "covering the desktop keeps the queued wallpaper visible with a waiting status, card badge, and idle polling");
            ApplyState(pending with { Active = options.Video, PendingVideo = "", Status = "已手动暂停" });
            Expect(CurrentTitle.Text == nextVideo.Name && ReferenceEquals(CurrentThumbnail.Source, nextVideo.Thumbnail) &&
                PlaybackStatus.Text == "已手动暂停" &&
                activeImage.BadgeVisibility == Visibility.Collapsed && nextVideo.BadgeText == "正在使用",
                "a successful switch keeps the new preview, clears the old badge, and clears the waiting status");
            ApplyState(original);
            ApplyState(pending);
            ApplyState(original with { Status = "已恢复原壁纸", Error = "无法加载所选壁纸", ErrorVideo = options.Video });
            await LoadItemThumbnailAsync(activeImage);
            Expect(CurrentTitle.Text == activeImage.Name && ReferenceEquals(CurrentThumbnail.Source, activeImage.Thumbnail),
                "the preview goes back to the confirmed wallpaper when switching fails");
            ApplyState(new CoreState { Videos = [options.Video, png.Path], Active = options.Video, Running = true, Volume = 75, Muted = false,
                BatteryPolicy = 1, SlideshowInterval = 30, SlideshowMode = 1, SlideshowScope = 2 });
            Expect(PauseButton.Visibility == Visibility.Visible && PauseButton.IsEnabled &&
                CurrentVolumePanel.Visibility == Visibility.Visible && CurrentVolumeSlider.IsEnabled &&
                CurrentVolumeLabel.Text == "75%", "switching back to video restores pause and volume controls");
            Expect(BatteryPolicySelector.SelectedIndex == 1 &&
                SlideshowIntervalSelector.SelectedIndex == 4 &&
                SlideshowModeSelector.SelectedIndex == 1 &&
                SlideshowScopeSelector.SelectedIndex == 2 &&
                SlideshowOptionsPanel.Visibility == Visibility.Visible &&
                !NextWallpaperButton.IsEnabled &&
                ResolveSlideshowIntervalIndex(0) == 0 && ResolveSlideshowIntervalIndex(10) == 2 && ResolveSlideshowIntervalIndex(1440) == 7,
                "battery policy, slideshow controls, and next-wallpaper scope gating reflect core state");
            ApplyState(state with { SlideshowInterval = 0, SlideshowScope = 0 });
            Expect(SlideshowIntervalSelector.SelectedIndex == 0 &&
                SlideshowOptionsPanel.Visibility == Visibility.Collapsed &&
                NextWallpaperButton.IsEnabled,
                "disabling slideshow collapses mode/scope options while keeping manual next-wallpaper enabled for multiple items");
            ApplyState(new CoreState
            {
                Version = CoreClient.ExpectedVersion,
                MuteOnOtherAudio = false,
                LibraryTruncated = 12,
                Folders =
                [
                    new() { Path = @"C:\SharedFolder", Available = true, ImageCount = 2, VideoCount = 3 },
                    new() { Path = @"C:\EmptyFolder", Available = false, ImageCount = 0, VideoCount = 0 }
                ],
                StandaloneFiles = [png.Path, options.Video],
                StandaloneFileStates = [true, false],
                Excluded = [@"C:\SharedFolder\excluded.mp4"]
            });
            var sourceResets = 0;
            imageSources.CollectionChanged += (_, change) => { if (change.Action == System.Collections.Specialized.NotifyCollectionChangedAction.Reset) ++sourceResets; };
            ApplyState(state with { ManualPaused = !state.ManualPaused });
            ApplyState(state with { StandaloneFiles = [png.Path], StandaloneFileStates = [true] });
            ApplyState(state with { StandaloneFiles = [png.Path, options.Video], StandaloneFileStates = [true, false] });
            Expect(sourceResets == 0 && !MuteOtherAudioToggle.IsOn && LibraryTruncatedBanner.Visibility == Visibility.Visible &&
                imageSources.Count == 2 && imageSources[0].IsFolder && imageSources[0].Path == @"C:\SharedFolder" &&
                !imageSources[1].IsFolder && imageSources[1].Path == png.Path && imageSources[1].IsAvailable &&
                videoSources.Count == 2 && videoSources[0].IsFolder && videoSources[0].Path == @"C:\SharedFolder" &&
                !videoSources[1].IsFolder && videoSources[1].Path == options.Video && !videoSources[1].IsAvailable &&
                emptyFolderSources.Count == 1 && emptyFolderSources[0].RelocateVisibility == Visibility.Visible &&
                EmptyFoldersCard.Visibility == Visibility.Visible &&
                excludedSources.Count == 1 && excludedSources[0].IsExcluded && ExcludedWallpapersCard.Visibility == Visibility.Visible &&
                RepairPathsButton.IsEnabled,
                "settings sources avoid churn on unrelated state updates and expose folder relocation, excluded restore and truncation notice");

            // Filter and sort controls on library page.
            ApplyState(new CoreState
            {
                Version = CoreClient.ExpectedVersion,
                Videos = [options.Video, png.Path, searchVideo],
                VideoSettings = [new() { Muted = false, Volume = 80 }, new(), new() { Muted = true }]
            });
            FilterSelector.SelectedIndex = 1;
            Expect(ImagesSection.Visibility == Visibility.Visible && VideosSection.Visibility == Visibility.Collapsed && images.Count == 1,
                "images-only filter hides the video section");
            FilterSelector.SelectedIndex = 3;
            Expect(ImagesSection.Visibility == Visibility.Collapsed && VideosSection.Visibility == Visibility.Visible &&
                videos.Count == 1 && videos[0].Path == options.Video,
                "audio-enabled filter surfaces only unmuted non-zero videos");
            FilterSelector.SelectedIndex = 0;
            SortSelector.SelectedIndex = 1;
            Expect(videos.Count == 2 &&
                StringComparer.CurrentCultureIgnoreCase.Compare(videos[0].FileName, videos[1].FileName) <= 0,
                "name sort orders wallpaper cards alphabetically");
            SortSelector.SelectedIndex = 0;

            ApplyState(new CoreState
            {
                Version = CoreClient.ExpectedVersion,
                Folders = [new() { Path = @"C:\EmptyFolder", Available = false, ImageCount = 0, VideoCount = 0 }]
            });
            Expect(RepairPathsButton.IsEnabled, "refresh/repair button stays enabled when folder sources exist");
            ApplyState(new CoreState { Version = CoreClient.ExpectedVersion });
            Expect(videos.Count == 0 && !StartupToggle.IsOn && StartupUpdateButton.Visibility == Visibility.Collapsed &&
                StartupUpdatePanel.Visibility == Visibility.Collapsed && EmptyFoldersCard.Visibility == Visibility.Collapsed &&
                ExcludedWallpapersCard.Visibility == Visibility.Collapsed && LibraryTruncatedBanner.Visibility == Visibility.Collapsed &&
                NotificationHost.Visibility == Visibility.Collapsed,
                "empty library, disabled startup, and closed notification host collapse cleanly");
            var duplicateRejected = false;
            try
            {
                _ = CoreClient.ValidateState(new CoreState
                {
                    Version = CoreClient.ExpectedVersion, Protocol = CoreClient.ExpectedProtocol, ProcessId = 1,
                    Videos = [options.Video, options.Video.ToUpperInvariant()],
                    VideoSettings = [new(), new()]
                }, 1);
            }
            catch (IOException) { duplicateRejected = true; }
            Expect(duplicateRejected, "snapshot validator rejects duplicate library paths");
            var diffItems = new System.Collections.ObjectModel.ObservableCollection<string>(["a", "b", "c", "d"]);
            var resets = 0;
            diffItems.CollectionChanged += (_, change) =>
            {
                if (change.Action == System.Collections.Specialized.NotifyCollectionChangedAction.Reset) ++resets;
            };
            SyncCollection(diffItems, ["b", "d"]);
            SyncCollection(diffItems, ["a", "b", "c", "d"]);
            Expect(resets == 0 && diffItems.SequenceEqual(["a", "b", "c", "d"]),
                "incremental search diffing updates collections in place without Reset container churn");
            Expect(!IsWindowVisible(handle) && !timer.IsEnabled, "check finishes without activation or core polling");
            report.WriteLine("RESULT PASS");
            Environment.ExitCode = 0;
        }
        catch (Exception error)
        {
            report.WriteLine(error);
            report.WriteLine("RESULT FAIL");
            Environment.ExitCode = 1;
        }
        finally { report.Flush(); Close(); }
    }

    private static void CheckWallpaperMenuLayout(MenuFlyout menu, ElementTheme theme, Action<bool, string> expect)
    {
        var submenu = (MenuFlyoutSubItem)menu.Items[2];
        var mute = (ToggleMenuFlyoutItem)menu.Items[3];
        var volume = (MenuFlyoutSubItem)menu.Items[4];
        var speed = (MenuFlyoutSubItem)menu.Items[5];
        var rows = menu.Items.Where(item => item is not MenuFlyoutSeparator)
            .Concat(submenu.Items)
            .Concat(volume.Items.Where(item => item is not MenuFlyoutSeparator))
            .Concat(speed.Items.Where(item => item is not MenuFlyoutSeparator)).ToArray();
        foreach (var row in rows)
        {
            row.RequestedTheme = theme;
            row.ApplyTemplate();
        }
        Grid Layout(Control control) => (Grid)VisualTreeHelper.GetChild(control, 0);
        FrameworkElement Part(Control control, string part) => (FrameworkElement)Layout(control).FindName(part);
        bool IsTrailing(Control control, string name)
        {
            var layout = Layout(control);
            var marker = Part(control, name);
            return Grid.GetColumn(marker) == layout.ColumnDefinitions.Count - 1 &&
                layout.ColumnDefinitions[1].Width.IsStar &&
                layout.ColumnDefinitions[^1].Width.Equals(Layout(mute).ColumnDefinitions[^1].Width) &&
                marker.HorizontalAlignment == HorizontalAlignment.Center && marker.VerticalAlignment == VerticalAlignment.Center;
        }

        expect(rows.All(row => Grid.GetColumn(Part(row, "TextBlock")) == 1 &&
            Part(row, "TextBlock").VerticalAlignment == VerticalAlignment.Center &&
            Layout(row).Padding.Equals(Layout(mute).Padding) && Layout(row).MinHeight == Layout(mute).MinHeight),
            $"{theme} wallpaper menu rows share label alignment, padding and minimum height");
        expect(IsTrailing(submenu, "SubItemChevron") && IsTrailing(volume, "SubItemChevron") && IsTrailing(speed, "SubItemChevron") && IsTrailing(mute, "CheckGlyph") &&
            submenu.Items.All(row => IsTrailing(row, "CheckGlyph")) &&
            volume.Items.OfType<RadioMenuFlyoutItem>().All(row => IsTrailing(row, "CheckGlyph")) &&
            speed.Items.OfType<RadioMenuFlyoutItem>().All(row => IsTrailing(row, "CheckGlyph")),
            $"{theme} all wallpaper checks share the trailing chevron column");
        var choice = (RadioMenuFlyoutItem)submenu.Items[0];
        var unselected = (RadioMenuFlyoutItem)submenu.Items[1];
        expect(Part(mute, "CheckGlyph").Opacity == 1 && Part(choice, "CheckGlyph").Opacity == 1 &&
            Part(unselected, "CheckGlyph").Opacity == 0, $"{theme} only checked options show a trailing check");
        mute.IsChecked = false;
        expect(Part(mute, "CheckGlyph").Opacity == 0 && IsTrailing(mute, "CheckGlyph"),
            $"{theme} toggling mute hides the check while preserving its column");
        mute.IsChecked = true;
    }

    [DllImport("user32.dll")] [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool IsWindowVisible(nint window);
}
