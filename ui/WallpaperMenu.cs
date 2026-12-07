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
        var apply = new MenuFlyoutItem { Text = "应用为壁纸", Icon = new SymbolIcon(Symbol.Play), Tag = video.Path };
        apply.Click += ApplyItem_Click;
        menu.Items.Add(apply);
        menu.Items.Add(new MenuFlyoutSeparator());
        var fit = new MenuFlyoutSubItem { Text = "画面适配" };
        var group = Guid.NewGuid().ToString("N");
        var modes = new[] { "填充（居中裁切）", "适应（保留全画面）", "拉伸铺满" };
        for (var index = 0; index < modes.Length; ++index)
        {
            var choice = new RadioMenuFlyoutItem { Text = modes[index], GroupName = group, IsChecked = video.Fit == index,
                Tag = video.Path, CommandParameter = index.ToString() };
            choice.Click += async (sender, _) =>
            {
                if (sender is RadioMenuFlyoutItem { IsChecked: true, Tag: string path, CommandParameter: string value })
                    await SendAsync("video-fit", path, value);
            };
            fit.Items.Add(choice);
        }
        menu.Items.Add(fit);
        var muted = new ToggleMenuFlyoutItem { Text = "静音播放", IsChecked = video.Muted, Tag = video.Path };
        muted.Click += async (_, _) => await SendAsync("video-mute", video.Path, muted.IsChecked ? "1" : "0");
        menu.Items.Add(muted);
        menu.Items.Add(new MenuFlyoutSeparator());
        var refresh = new MenuFlyoutItem { Text = "刷新缩略图", Icon = new SymbolIcon(Symbol.Refresh), Tag = video.Path };
        refresh.Click += RefreshThumbnail_Click;
        menu.Items.Add(refresh);
        var remove = new MenuFlyoutItem { Text = "从视频库移除", Icon = new SymbolIcon(Symbol.Delete), Tag = video.Path };
        remove.Click += RemoveItem_Click;
        menu.Items.Add(remove);
        return menu;
    }

    private void Wallpaper_ContextRequested(UIElement sender, ContextRequestedEventArgs args)
    {
        if (sender is not FrameworkElement { DataContext: VideoItem video } element) return;
        var menu = CreateWallpaperMenu(video);
        if (args.TryGetPosition(element, out var point)) menu.ShowAt(element, new FlyoutShowOptions { Position = point });
        else menu.ShowAt(element);
        args.Handled = true;
    }
}
