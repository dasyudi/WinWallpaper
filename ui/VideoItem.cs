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
    public string TooltipText => $"{FileName}\n{Path}";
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
    public int Speed { get; private set; } = 100;
    public bool IsMissing { get; private set; }
    public long? FileSizeBytes { get; private set; }
    public DateTime? LastWriteTimeUtc { get; private set; }
    public bool HasFileMetadata => FileSizeBytes.HasValue || IsMissing;
    internal void SetPreferences(WallpaperPreferences preferences)
    {
        var changed = Fit != preferences.Fit || Muted != preferences.Muted ||
            Volume != preferences.Volume || Speed != preferences.Speed;
        Fit = preferences.Fit;
        Muted = preferences.Muted;
        Volume = preferences.Volume;
        Speed = preferences.Speed;
        if (!changed) return;
        RefreshDetails();
        Changed(nameof(AudioIndicatorVisibility));
        Changed(nameof(AudioIndicatorText));
        Changed(nameof(AudioIndicatorTextVisibility));
    }
    internal void ApplyFileMetadata(bool exists, long sizeBytes, DateTime lastWriteUtc)
    {
        var prevMissing = IsMissing;
        IsMissing = !exists;
        if (exists)
        {
            FileSizeBytes = sizeBytes;
            LastWriteTimeUtc = lastWriteUtc;
            var ext = System.IO.Path.GetExtension(Path).TrimStart('.').ToUpperInvariant();
            baseDetails = $"{ext} · {FormatFileSize((ulong)Math.Max(0L, sizeBytes))}";
        }
        else
        {
            FileSizeBytes = null;
            LastWriteTimeUtc = null;
        }
        if (prevMissing != IsMissing || exists) RefreshDetails();
    }
    internal void ApplyKnownAvailability(bool available)
    {
        if (available && IsMissing)
        {
            IsMissing = false;
            RefreshDetails();
        }
        else if (!available && !IsMissing)
        {
            IsMissing = true;
            RefreshDetails();
        }
    }
    private ImageSource? thumbnail;
    public ImageSource? Thumbnail { get => thumbnail; private set { thumbnail = value; Changed(nameof(Thumbnail)); } }
    private string baseDetails;
    private string details;
    public string Details { get => details; private set { details = value; Changed(nameof(Details)); } }
    private bool active, pending, queued;
    private readonly ThumbnailLoadRequest thumbnailRequest;
    public Visibility ActiveVisibility => active ? Visibility.Visible : Visibility.Collapsed;
    public Visibility BadgeVisibility => active || pending ? Visibility.Visible : Visibility.Collapsed;
    public string BadgeText => pending ? (queued ? "等待应用" : "正在应用") : active ? "正在使用" : "";
    public Visibility AudioIndicatorVisibility => !IsImage && !Muted && Volume > 0 ? Visibility.Visible : Visibility.Collapsed;
    public string AudioIndicatorText => Volume < 100 ? $"{Volume}%" : "";
    public Visibility AudioIndicatorTextVisibility => !IsImage && !Muted && Volume is > 0 and < 100 ? Visibility.Visible : Visibility.Collapsed;
    public event PropertyChangedEventHandler? PropertyChanged;

    public VideoItem(string path)
    {
        Path = path;
        FileName = System.IO.Path.GetFileName(path);
        IsImage = IsImagePath(path);
        baseDetails = System.IO.Path.GetExtension(path).TrimStart('.').ToUpperInvariant();
        details = baseDetails;
        thumbnailRequest = new(LoadThumbnailCoreAsync);
    }
    public static string FormatFileSize(ulong bytes) => bytes switch
    {
        >= 1073741824UL => $"{bytes / 1073741824.0:0.##} GB",
        >= 1048576UL => $"{bytes / 1048576.0:0.#} MB",
        >= 1024UL => $"{bytes / 1024.0:0.#} KB",
        _ => $"{bytes} B"
    };
    public static string FormatSpeed(int speed)
    {
        var clamped = Math.Clamp(speed, CoreClient.MinSpeed, CoreClient.MaxSpeed);
        var whole = clamped / 100;
        var frac = clamped % 100;
        return frac % 10 == 0 ? $"{whole}.{frac / 10}×" : $"{whole}.{frac:00}×";
    }
    private void RefreshDetails()
    {
        if (IsMissing)
        {
            Details = "找不到原文件，可重新定位";
            return;
        }
        var fitLabel = Fit switch { 1 => " · 适应", 2 => " · 拉伸", _ => "" };
        var speedLabel = !IsImage && Speed != 100 ? $" · {FormatSpeed(Speed)}" : "";
        Details = baseDetails + fitLabel + speedLabel;
    }
    public void SetActive(bool value)
    {
        if (active == value) return;
        active = value;
        Changed(nameof(ActiveVisibility));
        Changed(nameof(BadgeVisibility));
        Changed(nameof(BadgeText));
    }
    public void SetPending(bool isPending, bool isQueued)
    {
        if (pending == isPending && queued == isQueued) return;
        pending = isPending;
        queued = isQueued;
        Changed(nameof(BadgeVisibility));
        Changed(nameof(BadgeText));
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
            var (computed, sizeBytes, lastWriteUtc, stream) = await Task.Run(async () =>
            {
                cancellationToken.ThrowIfCancellationRequested();
                var info = new FileInfo(Path);
                var length = Math.Max(0L, info.Length);
                var modified = info.LastWriteTimeUtc;
                var detailsText = $"{System.IO.Path.GetExtension(Path).TrimStart('.').ToUpperInvariant()} · {FormatFileSize((ulong)length)}";
                var file = await StorageFile.GetFileFromPathAsync(Path).AsTask(cancellationToken);
                var thumb = await file.GetThumbnailAsync(IsImage ? ThumbnailMode.PicturesView : ThumbnailMode.VideosView, 480, ThumbnailOptions.ResizeThumbnail)
                    .AsTask(cancellationToken);
                return (detailsText, length, modified, thumb);
            }, cancellationToken);
            using var ownedStream = stream;
            cancellationToken.ThrowIfCancellationRequested();
            IsMissing = false;
            FileSizeBytes = sizeBytes;
            LastWriteTimeUtc = lastWriteUtc;
            baseDetails = computed;
            if (ownedStream is null) { RefreshDetails(); return false; }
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
            RefreshDetails();
            Thumbnail = image;
            return true;
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested) { throw; }
        catch (Exception error)
        {
            if (!cancellationToken.IsCancellationRequested)
            {
                IsMissing = error is FileNotFoundException or DirectoryNotFoundException;
                baseDetails = "缩略图暂不可用";
                RefreshDetails();
            }
            return false;
        }
    }
    private void Changed(string name) => PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
}
