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
    public string PlaceholderGlyph => "\uE714";
    public int Fit { get; private set; }
    public bool Muted { get; private set; } = true;
    public int Volume { get; private set; } = 100;
    public int Speed { get; private set; } = 100;
    public bool Pinned { get; private set; }
    public bool Favorite { get; private set; }
    public bool IsMissing { get; private set; }
    public long? FileSizeBytes { get; private set; }
    public DateTime? LastWriteTimeUtc { get; private set; }
    public bool HasFileMetadata => FileSizeBytes.HasValue || IsMissing;
    internal void SetPreferences(WallpaperPreferences preferences)
    {
        var changed = Fit != preferences.Fit || Muted != preferences.Muted ||
            Volume != preferences.Volume || Speed != preferences.Speed ||
            Pinned != preferences.Pinned || Favorite != preferences.Favorite;
        Fit = preferences.Fit;
        Muted = preferences.Muted;
        Volume = preferences.Volume;
        Speed = preferences.Speed;
        Pinned = preferences.Pinned;
        Favorite = preferences.Favorite;
        if (!changed) return;
        Changed(nameof(Pinned));
        Changed(nameof(PinnedVisibility));
        Changed(nameof(Favorite));
        Changed(nameof(FavoriteVisibility));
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
        }
        else
        {
            FileSizeBytes = null;
            LastWriteTimeUtc = null;
        }
        if (prevMissing != IsMissing) Changed(nameof(MissingBadgeVisibility));
    }
    internal void ApplyKnownAvailability(bool available)
    {
        var nextMissing = !available;
        if (IsMissing == nextMissing) return;
        IsMissing = nextMissing;
        Changed(nameof(MissingBadgeVisibility));
    }
    private ImageSource? thumbnail;
    public ImageSource? Thumbnail { get => thumbnail; private set { thumbnail = value; Changed(nameof(Thumbnail)); } }
    private bool active, pending, queued, dragging;
    private int dropIndicatorSide;
    private readonly ThumbnailLoadRequest thumbnailRequest;
    public Visibility ActiveVisibility => active ? Visibility.Visible : Visibility.Collapsed;
    public Visibility BadgeVisibility => active || pending ? Visibility.Visible : Visibility.Collapsed;
    public string BadgeText => pending ? (queued ? "等待应用" : "正在应用") : active ? "正在使用" : "";
    public Visibility MissingBadgeVisibility => IsMissing ? Visibility.Visible : Visibility.Collapsed;
    public Visibility PinnedVisibility => Pinned ? Visibility.Visible : Visibility.Collapsed;
    public Visibility FavoriteVisibility => Favorite ? Visibility.Visible : Visibility.Collapsed;
    public double CardOpacity => dragging ? 0.38 : 1.0;
    public Visibility DropBeforeVisibility => dropIndicatorSide < 0 ? Visibility.Visible : Visibility.Collapsed;
    public Visibility DropAfterVisibility => dropIndicatorSide > 0 ? Visibility.Visible : Visibility.Collapsed;
    public Visibility DropHighlightVisibility => dropIndicatorSide != 0 ? Visibility.Visible : Visibility.Collapsed;
    public Visibility AudioIndicatorVisibility => !Muted && Volume > 0 ? Visibility.Visible : Visibility.Collapsed;
    public string AudioIndicatorText => Volume < 100 ? $"{Volume}%" : "";
    public Visibility AudioIndicatorTextVisibility => !Muted && Volume is > 0 and < 100 ? Visibility.Visible : Visibility.Collapsed;
    public event PropertyChangedEventHandler? PropertyChanged;

    internal void SetDragging(bool value)
    {
        if (dragging == value) return;
        dragging = value;
        Changed(nameof(CardOpacity));
    }

    internal void SetDropIndicator(int side)
    {
        var normalized = side < 0 ? -1 : side > 0 ? 1 : 0;
        if (dropIndicatorSide == normalized) return;
        dropIndicatorSide = normalized;
        Changed(nameof(DropBeforeVisibility));
        Changed(nameof(DropAfterVisibility));
        Changed(nameof(DropHighlightVisibility));
    }

    public VideoItem(string path)
    {
        Path = path;
        FileName = System.IO.Path.GetFileName(path);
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
            var (sizeBytes, lastWriteUtc, stream) = await Task.Run(async () =>
            {
                cancellationToken.ThrowIfCancellationRequested();
                var info = new FileInfo(Path);
                var length = Math.Max(0L, info.Length);
                var modified = info.LastWriteTimeUtc;
                var file = await StorageFile.GetFileFromPathAsync(Path).AsTask(cancellationToken);
                var thumb = await file.GetThumbnailAsync(ThumbnailMode.VideosView, 480, ThumbnailOptions.ResizeThumbnail)
                    .AsTask(cancellationToken);
                return (length, modified, thumb);
            }, cancellationToken);
            using var ownedStream = stream;
            cancellationToken.ThrowIfCancellationRequested();
            var prevMissing = IsMissing;
            IsMissing = false;
            FileSizeBytes = sizeBytes;
            LastWriteTimeUtc = lastWriteUtc;
            if (prevMissing) Changed(nameof(MissingBadgeVisibility));
            if (ownedStream is null) return false;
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
            Thumbnail = image;
            return true;
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested) { throw; }
        catch (Exception error)
        {
            if (!cancellationToken.IsCancellationRequested)
            {
                var nextMissing = error is FileNotFoundException or DirectoryNotFoundException;
                if (IsMissing != nextMissing)
                {
                    IsMissing = nextMissing;
                    Changed(nameof(MissingBadgeVisibility));
                }
            }
            return false;
        }
    }
    private void Changed(string name) => PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
}
