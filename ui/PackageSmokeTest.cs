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
            foreach (var theme in new[] { ElementTheme.Light, ElementTheme.Dark })
            {
                Root.RequestedTheme = theme;
                Navigation.ApplyTemplate();
                CoverageSelector.ApplyTemplate();
                StartupToggle.ApplyTemplate();
                Expect(Root.Resources["SettingsCard"] is Style, $"settings styles resolve in {theme} theme");
            }
            var destinations = Navigation.MenuItems.Cast<NavigationViewItem>().ToArray();
            Expect(destinations.Length == 2 && destinations.Select(destination => destination.Content as string).SequenceEqual(["壁纸", "设置"]) &&
                destinations.All(destination => destination.Icon is null &&
                    destination.ContentTemplate.LoadContent() is StackPanel { Orientation: Orientation.Vertical, HorizontalAlignment: HorizontalAlignment.Center } content &&
                    content.Children.Count == 2 && content.Children[0] is SymbolIcon { HorizontalAlignment: HorizontalAlignment.Center } &&
                    content.Children[1] is TextBlock { TextAlignment: TextAlignment.Center, HorizontalAlignment: HorizontalAlignment.Center }),
                "navigation exposes two short labels and centers the icon above the text");
            Navigation.SelectedItem = destinations[1];
            Expect(PlaybackPage.Visibility == Visibility.Visible && LibraryPage.Visibility == Visibility.Collapsed,
                "settings navigation opens the settings page");
            Navigation.SelectedItem = destinations[0];
            Expect(LibraryPage.Visibility == Visibility.Visible && PlaybackPage.Visibility == Visibility.Collapsed,
                "wallpaper navigation returns to the library page");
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
            var alternate = Path.Combine(options.ReportDirectory, "other-wallpaper.mp4");
            ApplyState(new CoreState { Videos = [options.Video, alternate], VideoSettings = [new(), new() { Fit = 2, Muted = false }] });
            var firstMenu = CreateWallpaperMenu(videos[0]);
            var secondMenu = CreateWallpaperMenu(videos[1]);
            var firstModes = ((MenuFlyoutSubItem)firstMenu.Items[2]).Items.Cast<RadioMenuFlyoutItem>().ToArray();
            var secondModes = ((MenuFlyoutSubItem)secondMenu.Items[2]).Items.Cast<RadioMenuFlyoutItem>().ToArray();
            Expect(firstModes.Length == 3 && firstModes[0].IsChecked && secondModes[2].IsChecked &&
                firstModes[0].GroupName != secondModes[0].GroupName, "wallpaper fit menu choices are independent radio groups");
            Expect(((ToggleMenuFlyoutItem)firstMenu.Items[3]).IsChecked && !((ToggleMenuFlyoutItem)secondMenu.Items[3]).IsChecked,
                "each wallpaper context menu shows its own mute preference");
            Expect(secondModes.All(choice => choice.Tag as string == alternate) &&
                ((ToggleMenuFlyoutItem)secondMenu.Items[3]).Tag as string == alternate,
                "editing an inactive wallpaper targets its own path");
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
                PauseButton.Visibility == Visibility.Collapsed && StopButton.IsEnabled &&
                CreateWallpaperMenu(images[0]).Items.All(menuItem => menuItem is not ToggleMenuFlyoutItem),
                "static wallpapers have a separate library and can be unapplied without showing playback controls");
            ApplyState(new CoreState { Videos = [options.Video, png.Path], Active = options.Video, Running = true });
            Expect(PauseButton.Visibility == Visibility.Visible && PauseButton.IsEnabled, "switching back to video restores pause");
            ApplyState(new CoreState { Version = CoreClient.ExpectedVersion });
            Expect(videos.Count == 0 && !StartupToggle.IsOn && StartupUpdateButton.Visibility == Visibility.Collapsed, "empty library and disabled startup state apply");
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
        var rows = menu.Items.Where(item => item is not MenuFlyoutSeparator).Concat(submenu.Items).ToArray();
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
        expect(IsTrailing(submenu, "SubItemChevron") && IsTrailing(mute, "CheckGlyph") &&
            submenu.Items.All(row => IsTrailing(row, "CheckGlyph")), $"{theme} all wallpaper checks share the trailing chevron column");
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
