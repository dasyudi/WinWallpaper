using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Input;

namespace Wallpaper.UI;

public sealed partial class MainWindow
{
    private MenuFlyout CreateWallpaperMenu(VideoItem video)
    {
        var menu = new MenuFlyout();
        var resources = Application.Current.Resources;
        var itemTemplate = (ControlTemplate)resources["WallpaperMenuItemTemplate"];
        var subItemTemplate = (ControlTemplate)resources["WallpaperMenuSubItemTemplate"];
        var apply = new MenuFlyoutItem { Text = "应用为壁纸", Icon = MenuIcon("\uE768"), Tag = video.Path, Template = itemTemplate };
        apply.Click += ApplyItem_Click;
        menu.Items.Add(apply);
        var pin = new ToggleMenuFlyoutItem
        {
            Text = "置顶壁纸", IsChecked = video.Pinned, Tag = video.Path,
            Icon = MenuIcon("\uE718"), Template = itemTemplate
        };
        pin.Click += async (_, _) => await SendAsync("video-pin", video.Path, pin.IsChecked ? "1" : "0");
        menu.Items.Add(pin);
        var favorite = new ToggleMenuFlyoutItem
        {
            Text = "收藏壁纸", IsChecked = video.Favorite, Tag = video.Path,
            Icon = MenuIcon(video.Favorite ? "\uE735" : "\uE734"), Template = itemTemplate
        };
        favorite.Click += async (_, _) => await SendAsync("video-favorite", video.Path, favorite.IsChecked ? "1" : "0");
        menu.Items.Add(favorite);
        menu.Items.Add(new MenuFlyoutSeparator());
        var fit = new MenuFlyoutSubItem
        {
            Text = "画面适配",
            Icon = MenuIcon("\uE740"),
            Template = subItemTemplate
        };
        var group = Guid.NewGuid().ToString("N");
        var modes = new[] { "填充（居中裁切）", "适应（保留全画面）", "拉伸铺满" };
        for (var index = 0; index < modes.Length; ++index)
        {
            var choice = new RadioMenuFlyoutItem { Text = modes[index], GroupName = group, IsChecked = video.Fit == index,
                Tag = video.Path, CommandParameter = index.ToString(), Template = itemTemplate };
            choice.Click += async (sender, _) =>
            {
                if (sender is RadioMenuFlyoutItem { IsChecked: true, Tag: string path, CommandParameter: string value })
                    await SendAsync("video-fit", path, value);
            };
            fit.Items.Add(choice);
        }
        menu.Items.Add(fit);
        var muted = new ToggleMenuFlyoutItem
        {
            Text = "静音播放", IsChecked = video.Muted, Tag = video.Path,
            Icon = MenuIcon(video.Muted ? "\uE74F" : "\uE767"), Template = itemTemplate
        };
        muted.Click += async (_, _) => await SendAsync("video-mute", video.Path, muted.IsChecked ? "1" : "0");
        menu.Items.Add(muted);
        var volume = new MenuFlyoutSubItem
        {
            Text = $"音量（{video.Volume}%）",
            Icon = MenuIcon(video.Muted || video.Volume == 0 ? "\uE74F" : "\uE767"),
            Tag = video.Path,
            Template = subItemTemplate
        };
        var volumeGroup = Guid.NewGuid().ToString("N");
        var presets = new (string Label, int Value)[]
        {
            ("100%", 100),
            ("75%", 75),
            ("50%", 50),
            ("25%", 25),
            ("0%（关闭发声）", 0)
        };
        foreach (var (label, value) in presets)
        {
            var choice = new RadioMenuFlyoutItem
            {
                Text = label, GroupName = volumeGroup, IsChecked = video.Volume == value,
                Tag = video.Path, CommandParameter = value.ToString(), Template = itemTemplate
            };
            choice.Click += async (sender, _) =>
            {
                if (sender is RadioMenuFlyoutItem { IsChecked: true, Tag: string path, CommandParameter: string level })
                    await SendAsync("video-volume", path, level);
            };
            volume.Items.Add(choice);
        }
        volume.Items.Add(new MenuFlyoutSeparator());
        var customVolume = new MenuFlyoutItem
        {
            Text = "自定义音量…",
            Tag = video.Path,
            Template = itemTemplate
        };
        customVolume.Click += async (_, _) => await ShowVolumeDialogAsync(video);
        volume.Items.Add(customVolume);
        menu.Items.Add(volume);

        var speed = new MenuFlyoutSubItem
        {
            Text = $"播放倍速（{VideoItem.FormatSpeed(video.Speed)}）",
            Icon = MenuIcon("\uEC4A"),
            Tag = video.Path,
            Template = subItemTemplate
        };
        var speedGroup = Guid.NewGuid().ToString("N");
        var speedPresets = new (string Label, int Value)[]
        {
            ("0.5×", 50),
            ("0.75×", 75),
            ("1.0×（正常）", 100),
            ("1.25×", 125),
            ("1.5×", 150),
            ("2.0×", 200)
        };
        foreach (var (label, value) in speedPresets)
        {
            var choice = new RadioMenuFlyoutItem
            {
                Text = label, GroupName = speedGroup, IsChecked = video.Speed == value,
                Tag = video.Path, CommandParameter = value.ToString(), Template = itemTemplate
            };
            choice.Click += async (sender, _) =>
            {
                if (sender is RadioMenuFlyoutItem { IsChecked: true, Tag: string path, CommandParameter: string rate })
                    await SendAsync("video-speed", path, rate);
            };
            speed.Items.Add(choice);
        }
        menu.Items.Add(speed);
        menu.Items.Add(new MenuFlyoutSeparator());
        var exists = !video.IsMissing && File.Exists(video.Path);
        if (!exists || video.IsMissing)
        {
            var relocate = new MenuFlyoutItem { Text = "重新定位…", Icon = MenuIcon("\uE8DA"), Tag = video.Path, Template = itemTemplate };
            relocate.Click += async (sender, _) =>
            {
                if (sender is MenuFlyoutItem { Tag: string path }) await RelocateWallpaperAsync(path);
            };
            menu.Items.Add(relocate);
        }
        var reveal = new MenuFlyoutItem
        {
            Text = "在文件资源管理器中显示", Icon = MenuIcon("\uE838"), Tag = video.Path,
            IsEnabled = exists, Template = itemTemplate
        };
        reveal.Click += (sender, _) =>
        {
            if (sender is MenuFlyoutItem { Tag: string path }) ShellHelpers.RevealInExplorer(path);
        };
        menu.Items.Add(reveal);
        var details = new MenuFlyoutItem { Text = "查看文件信息", Icon = MenuIcon("\uE946"), Tag = video.Path, Template = itemTemplate };
        details.Click += async (sender, _) =>
        {
            if (sender is MenuFlyoutItem { Tag: string path }) await ShowFileDetailsAsync(path);
        };
        menu.Items.Add(details);
        var refresh = new MenuFlyoutItem { Text = "刷新缩略图", Icon = MenuIcon("\uE72C"), Tag = video.Path, Template = itemTemplate };
        refresh.Click += RefreshThumbnail_Click;
        menu.Items.Add(refresh);
        menu.Items.Add(new MenuFlyoutSeparator());
        var remove = new MenuFlyoutItem { Text = "从壁纸库移除", Icon = MenuIcon("\uE74D"), Tag = video.Path, Template = itemTemplate };
        remove.Click += async (sender, _) =>
        {
            if (sender is MenuFlyoutItem { Tag: string path } && FindItem(path) is { } target)
                await RemoveWallpaperAsync(target);
        };
        menu.Items.Add(remove);
        return menu;
    }

    private static FontIcon MenuIcon(string glyph) => new()
    {
        Glyph = glyph, FontSize = 16, Width = 16, Height = 16,
        Margin = new Thickness(0, 0, 8, 0)
    };

    private async Task ShowVolumeDialogAsync(VideoItem video)
    {
        if (closing || dialogOpen) return;
        var slider = new Slider { Minimum = 0, Maximum = 100, StepFrequency = 1, Value = video.Volume };
        var valueText = new TextBlock
        {
            Text = $"{video.Volume}%",
            Style = (Style)Application.Current.Resources["BodyStrongTextBlockStyle"],
            HorizontalAlignment = HorizontalAlignment.Right
        };
        slider.ValueChanged += (_, args) => valueText.Text = $"{(int)Math.Round(args.NewValue)}%";
        var panel = new StackPanel { Spacing = 8, MinWidth = 280 };
        panel.Children.Add(valueText);
        panel.Children.Add(slider);
        panel.Children.Add(new TextBlock
        {
            Text = "音量为 0% 或静音时将彻底关闭发声模块",
            Style = (Style)Application.Current.Resources["CaptionTextBlockStyle"],
            Foreground = (Microsoft.UI.Xaml.Media.Brush)Application.Current.Resources["TextFillColorSecondaryBrush"]
        });
        var dialog = new ContentDialog
        {
            XamlRoot = Root.XamlRoot,
            RequestedTheme = Root.RequestedTheme,
            Title = $"音量 · {video.Name}",
            Content = panel,
            PrimaryButtonText = "确定",
            CloseButtonText = "取消",
            DefaultButton = ContentDialogButton.Primary
        };
        ContentDialogResult result;
        dialogOpen = true;
        try { result = await dialog.ShowAsync(); }
        finally { dialogOpen = false; }
        if (result == ContentDialogResult.Primary && !closing)
        {
            var selected = Math.Clamp((int)Math.Round(slider.Value), 0, 100);
            await SendAsync("video-volume", video.Path, selected.ToString());
        }
    }

    private void Wallpaper_ContextRequested(UIElement sender, ContextRequestedEventArgs args)
    {
        if (sender is not FrameworkElement { DataContext: VideoItem video } element) return;
        SelectWallpaperItem(video);
        var menu = CreateWallpaperMenu(video);
        if (args.TryGetPosition(element, out var point)) menu.ShowAt(element, new FlyoutShowOptions { Position = point });
        else menu.ShowAt(element);
        args.Handled = true;
    }
}
