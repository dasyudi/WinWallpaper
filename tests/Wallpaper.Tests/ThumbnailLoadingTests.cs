using Wallpaper.UI;

namespace Wallpaper.Tests;

[TestClass]
public sealed class ThumbnailLoadingTests
{
    private sealed class Clock : TimeProvider
    {
        private DateTimeOffset current = DateTimeOffset.UtcNow;
        public override DateTimeOffset GetUtcNow() => current;
        public void Advance() => current = current.AddSeconds(11);
    }

    [TestMethod]
    public async Task DuplicateRequestsShareOneLoadAndCacheItsSuccess()
    {
        var finish = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var calls = 0;
        var request = new ThumbnailLoadRequest(async _ => { Interlocked.Increment(ref calls); await finish.Task; return true; });
        var first = request.LoadAsync();
        var second = request.LoadAsync();
        Assert.AreSame(first, second);
        finish.SetResult();
        await Task.WhenAll(first, second).WaitAsync(TimeSpan.FromSeconds(5));
        await request.LoadAsync();
        Assert.AreEqual(1, calls);
    }

    [TestMethod]
    public async Task FailedLoadCanBeRetriedAfterCooldown()
    {
        var clock = new Clock();
        var calls = 0;
        var request = new ThumbnailLoadRequest(_ => Task.FromResult(++calls > 1), clock);
        await request.LoadAsync();
        await request.LoadAsync();
        Assert.AreEqual(1, calls);
        clock.Advance();
        await request.LoadAsync();
        await request.LoadAsync();
        Assert.AreEqual(2, calls);
    }

    [TestMethod]
    public async Task ExplicitRefreshBypassesCooldownAndSuccessfulCache()
    {
        var calls = 0;
        var request = new ThumbnailLoadRequest(_ => Task.FromResult(++calls > 1));
        await request.LoadAsync();
        await request.LoadAsync(force: true);
        await request.LoadAsync(force: true);
        Assert.AreEqual(3, calls);
    }

    [TestMethod]
    public async Task CanceledLoadDoesNotPoisonTheNextRequest()
    {
        using var cancellation = new CancellationTokenSource();
        var started = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var calls = 0;
        var request = new ThumbnailLoadRequest(async token =>
        {
            if (++calls == 1) { started.SetResult(); await Task.Delay(Timeout.Infinite, token); }
            return true;
        });
        var first = request.LoadAsync(cancellation.Token);
        await started.Task.WaitAsync(TimeSpan.FromSeconds(5));
        cancellation.Cancel();
        await Assert.ThrowsAsync<OperationCanceledException>(() => first);
        await request.LoadAsync();
        Assert.AreEqual(2, calls);
    }

    [TestMethod]
    public async Task FaultedLoadReleasesItsSharedTask()
    {
        var calls = 0;
        var request = new ThumbnailLoadRequest(_ => ++calls == 1
            ? Task.FromException<bool>(new IOException("unavailable")) : Task.FromResult(true));
        await Assert.ThrowsAsync<IOException>(() => request.LoadAsync());
        await request.LoadAsync();
        Assert.AreEqual(2, calls);
    }

    [TestMethod]
    public async Task QueueLimitsConcurrentReads()
    {
        var queue = new ThumbnailWorkQueue(2);
        var finish = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var twoStarted = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var sync = new object();
        int active = 0, maximum = 0, started = 0;
        var requests = Enumerable.Range(0, 8).Select(_ => queue.RunAsync(async token =>
        {
            var count = Interlocked.Increment(ref active);
            lock (sync) maximum = Math.Max(maximum, count);
            if (Interlocked.Increment(ref started) == 2) twoStarted.SetResult();
            await finish.Task.WaitAsync(token);
            Interlocked.Decrement(ref active);
        }, CancellationToken.None)).ToArray();
        await twoStarted.Task.WaitAsync(TimeSpan.FromSeconds(5));
        Assert.AreEqual(2, started);
        finish.SetResult();
        await Task.WhenAll(requests).WaitAsync(TimeSpan.FromSeconds(5));
        Assert.AreEqual(2, maximum);
        Assert.AreEqual(8, started);
    }

    [TestMethod]
    public async Task RecycledContainerIsSkippedBeforeReadingItsFile()
    {
        var queue = new ThumbnailWorkQueue(1);
        var finish = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var first = queue.RunAsync(_ => finish.Task, CancellationToken.None);
        var needed = true;
        var reads = 0;
        var second = queue.RunAsync(_ => { ++reads; return Task.CompletedTask; }, CancellationToken.None, () => needed);
        needed = false;
        finish.SetResult();
        await Task.WhenAll(first, second).WaitAsync(TimeSpan.FromSeconds(5));
        Assert.AreEqual(0, reads);
    }

    [TestMethod]
    public async Task ClosingCancelsQueuedReadsAndLeavesTheQueueUsable()
    {
        var queue = new ThumbnailWorkQueue(1);
        var finish = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var first = queue.RunAsync(_ => finish.Task, CancellationToken.None);
        using var cancellation = new CancellationTokenSource();
        var reads = 0;
        var second = queue.RunAsync(_ => { ++reads; return Task.CompletedTask; }, cancellation.Token);
        cancellation.Cancel();
        await Assert.ThrowsAsync<OperationCanceledException>(() => second);
        finish.SetResult();
        await first;
        await queue.RunAsync(_ => { ++reads; return Task.CompletedTask; }, CancellationToken.None);
        Assert.AreEqual(1, reads);
    }

    [TestMethod]
    public async Task EvictedLoadCanReloadWithoutForce()
    {
        var calls = 0;
        var request = new ThumbnailLoadRequest(_ => Task.FromResult(++calls >= 1));
        await request.LoadAsync();
        await request.LoadAsync();
        Assert.AreEqual(1, calls);
        request.Evict();
        await request.LoadAsync();
        Assert.AreEqual(2, calls);
    }
}
