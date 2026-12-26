namespace Wallpaper.UI;

internal sealed class ThumbnailWorkQueue(int concurrency)
{
    private readonly SemaphoreSlim slots = new(concurrency, concurrency);

    public async Task RunAsync(Func<CancellationToken, Task> work, CancellationToken cancellationToken,
        Func<bool>? isNeeded = null)
    {
        await slots.WaitAsync(cancellationToken);
        try
        {
            cancellationToken.ThrowIfCancellationRequested();
            if (isNeeded?.Invoke() != false) await work(cancellationToken);
        }
        finally { slots.Release(); }
    }
}

internal sealed class ThumbnailLoadRequest(Func<CancellationToken, Task<bool>> load,
    TimeProvider? clock = null)
{
    private readonly TimeProvider time = clock ?? TimeProvider.System;
    private readonly object sync = new();
    private Task? loading;
    private bool loaded;
    private DateTimeOffset retryAfter;

    public Task LoadAsync(CancellationToken cancellationToken = default, bool force = false)
    {
        cancellationToken.ThrowIfCancellationRequested();
        lock (sync)
        {
            if (loading is not null) return loading;
            if (!force && (loaded || time.GetUtcNow() < retryAfter)) return Task.CompletedTask;
            return loading = LoadCoreAsync(cancellationToken);
        }
    }

    private async Task LoadCoreAsync(CancellationToken cancellationToken)
    {
        // Assign the shared task before a synchronously completing loader can reset it.
        await Task.Yield();
        try
        {
            var success = await load(cancellationToken);
            lock (sync)
            {
                loaded = success;
                retryAfter = success ? default : time.GetUtcNow().AddSeconds(10);
            }
        }
        finally { lock (sync) loading = null; }
    }

    public void Evict()
    {
        lock (sync)
        {
            if (loading is not null) return;
            loaded = false;
            retryAfter = default;
        }
    }
}
