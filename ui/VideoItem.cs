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
    internal string FileName { get; }
    public string Name => System.IO.Path.GetFileNameWithoutExtension(FileName);
    private static readonly string[] ImageExtensions =
        [".jpg", ".jpeg", ".jfif", ".png", ".bmp", ".gif", ".tif", ".tiff", ".ico", ".webp", ".heic", ".heif", ".avif"];
    internal static IEnumerable<string> SupportedImageExtensions => ImageExtensions;
    internal static bool IsImagePath(string path) =>
        ImageExtensions.Contains(System.IO.Path.GetExtension(path), StringComparer.OrdinalIgnoreCase);
    public bool IsImage { get; }
    public string PlaceholderGlyph => IsImage ? "\uEB9F" : "\uE714";
    public int Fit { get; private set; }
    public bool Muted { get; private set; } = true;
    public int Volume { get; private set; } = 100;
    internal void SetPreferences(WallpaperPreferences preferences) { Fit = preferences.Fit; Muted = preferences.Muted; Volume = preferences.Volume; }
    private ImageSource? thumbnail;
    public ImageSource? Thumbnail { get => thumbnail; private set { thumbnail = value; Changed(nameof(Thumbnail)); } }
    private string details;
    public string Details { get => details; private set { details = value; Changed(nameof(Details)); } }
    private bool active;
    private readonly ThumbnailLoadRequest thumbnailRequest;
    public Visibility ActiveVisibility => active ? Visibility.Visible : Visibility.Collapsed;
    public event PropertyChangedEventHandler? PropertyChanged;

    public VideoItem(string path)
    {
        Path = path;
        FileName = System.IO.Path.GetFileName(path);
        IsImage = IsImagePath(path);
        details = System.IO.Path.GetExtension(path).TrimStart('.').ToUpperInvariant();
        thumbnailRequest = new(LoadThumbnailCoreAsync);
    }
    public void SetActive(bool value)
    {
        if (active == value) return;
        active = value; Changed(nameof(ActiveVisibility));
    }
    public Task LoadThumbnailAsync(CancellationToken cancellationToken = default, bool force = false) =>
        thumbnailRequest.LoadAsync(cancellationToken, force);

    internal void EvictThumbnail()
    {
        if (thumbnail is null) return;
        Thumbnail = null;
        thumbnailRequest.Evict();
    }

    private async Task<bool> LoadThumbnailCoreAsync(CancellationToken cancellationToken)
    {
        try
        {
            var (details, stream) = await Task.Run(async () =>
            {
                cancellationToken.ThrowIfCancellationRequested();
                var sizeBytes = new FileInfo(Path).Length;
                var computed = $"{System.IO.Path.GetExtension(Path).TrimStart('.').ToUpperInvariant()} · {sizeBytes / 1048576.0:0.#} MB";
                var file = await StorageFile.GetFileFromPathAsync(Path).AsTask(cancellationToken);
                var thumb = await file.GetThumbnailAsync(IsImage ? ThumbnailMode.PicturesView : ThumbnailMode.VideosView, 480, ThumbnailOptions.ResizeThumbnail)
                    .AsTask(cancellationToken);
                return (computed, thumb);
            }, cancellationToken);
            using var ownedStream = stream;
            cancellationToken.ThrowIfCancellationRequested();
            if (ownedStream is null) { Details = details; return false; }
            var image = new BitmapImage();
            if (ownedStream.OriginalHeight > ownedStream.OriginalWidth)
            {
                if (ownedStream.OriginalHeight > 0)
                    image.DecodePixelHeight = Math.Min(480, (int)ownedStream.OriginalHeight);
            }
            else
            {
                if (ownedStream.OriginalWidth > 0)
                    image.DecodePixelWidth = Math.Min(480, (int)ownedStream.OriginalWidth);
            }
            await image.SetSourceAsync(ownedStream).AsTask(cancellationToken);
            cancellationToken.ThrowIfCancellationRequested();
            Details = details;
            Thumbnail = image;
            return true;
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested) { throw; }
        catch (Exception error)
        {
            if (!cancellationToken.IsCancellationRequested)
                Details = error is FileNotFoundException or DirectoryNotFoundException
                    ? "找不到原文件，可重新定位" : "缩略图暂不可用";
            return false;
        }
    }
    private void Changed(string name) => PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
}
