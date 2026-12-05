using System.ComponentModel;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Windows.Storage;
using Windows.Storage.FileProperties;

namespace Wallpaper.UI;

public sealed class VideoItem : INotifyPropertyChanged
{
    public string Path { get; }
    public string Name => System.IO.Path.GetFileNameWithoutExtension(Path);
    private ImageSource? thumbnail;
    public ImageSource? Thumbnail { get => thumbnail; private set { thumbnail = value; Changed(nameof(Thumbnail)); } }
    private string details;
    public string Details { get => details; private set { details = value; Changed(nameof(Details)); } }
    private bool active;
    private Task? thumbnailLoading;
    public Visibility ActiveVisibility => active ? Visibility.Visible : Visibility.Collapsed;
    public event PropertyChangedEventHandler? PropertyChanged;

    public VideoItem(string path)
    {
        Path = path;
        details = File.Exists(path) ? System.IO.Path.GetExtension(path).TrimStart('.').ToUpperInvariant() : "原文件已移动，请重新导入";
    }
    public void SetActive(bool value)
    {
        if (active == value) return;
        active = value; Changed(nameof(ActiveVisibility));
    }
    public Task LoadThumbnailAsync() => thumbnailLoading ??= LoadThumbnailCoreAsync();

    private async Task LoadThumbnailCoreAsync()
    {
        try
        {
            var file = await StorageFile.GetFileFromPathAsync(Path);
            var properties = await file.GetBasicPropertiesAsync();
            Details = $"{System.IO.Path.GetExtension(Path).TrimStart('.').ToUpperInvariant()} · {properties.Size / 1048576.0:0.#} MB";
            using var stream = await file.GetThumbnailAsync(ThumbnailMode.VideosView, 480, ThumbnailOptions.UseCurrentScale);
            if (stream is null) return;
            var image = new BitmapImage();
            await image.SetSourceAsync(stream);
            Thumbnail = image;
        }
        catch (Exception) { /* Unavailable codecs or moved source: keep the native placeholder. */ }
    }
    private void Changed(string name) => PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
}
