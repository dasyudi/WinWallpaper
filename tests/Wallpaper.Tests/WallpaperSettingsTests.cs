using System.Text.Json;
using Wallpaper.UI;

namespace Wallpaper.Tests;

[TestClass]
public sealed class WallpaperSettingsTests
{
    private static CoreState Snapshot => new() { Version = CoreClient.ExpectedVersion, Protocol = 2, ProcessId = 42,
        Videos = [@"C:\wallpapers\a.mp4", @"C:\wallpapers\b.mp4"], Active = @"C:\wallpapers\a.mp4",
        VideoSettings = [new() { Fit = 1, Muted = true }, new() { Fit = 2, Muted = false }] };

    [TestMethod]
    public void PerWallpaperSettingsRemainPairedWithTheirVideoPaths()
    {
        var state = CoreClient.ValidateState(Snapshot, 42);
        Assert.AreEqual(1, state.VideoSettings[0].Fit);
        Assert.IsTrue(state.VideoSettings[0].Muted);
        Assert.AreEqual(2, state.VideoSettings[1].Fit);
        Assert.IsFalse(state.VideoSettings[1].Muted);
    }

    [TestMethod]
    public void IncompleteOrInvalidWallpaperSettingsAreRejected()
    {
        foreach (var settings in new WallpaperPreferences[][] { [], [new()], [new(), new() { Fit = 3 }], [new(), null!] })
            Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { VideoSettings = settings }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { Videos = [@"C:\wallpapers\a.mp4", @"C:\wallpapers\A.mp4"] }, 42));
    }

    [TestMethod]
    public void NativeSettingsSnapshotDeserializesWithIndependentPreferences()
    {
        var root = new DirectoryInfo(AppContext.BaseDirectory);
        while (root is not null && !File.Exists(Path.Combine(root.FullName, "Wallpaper.Core.vcxproj"))) root = root.Parent;
        Assert.IsNotNull(root);
        var snapshot = JsonSerializer.Deserialize<CoreState>(File.ReadAllText(Path.Combine(root.FullName, "artifacts", "background", "settings-status.json")))!;
        var state = CoreClient.ValidateState(snapshot with { Version = CoreClient.ExpectedVersion }, snapshot.ProcessId);
        Assert.HasCount(2, state.Videos);
        Assert.IsTrue(state.VideoSettings[0].Muted);
        Assert.AreEqual(1, state.VideoSettings[0].Fit);
        Assert.IsFalse(state.VideoSettings[1].Muted);
        Assert.AreEqual(2, state.VideoSettings[1].Fit);
        Assert.AreEqual(state.Videos[1], state.Active);
        Assert.IsFalse(state.Muted);
        Assert.AreEqual(2, state.Fit);
    }
}
