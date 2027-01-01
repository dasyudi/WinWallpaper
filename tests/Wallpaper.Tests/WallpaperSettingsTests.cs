using System.Text.Json;
using Wallpaper.UI;

namespace Wallpaper.Tests;

[TestClass]
public sealed class WallpaperSettingsTests
{
    private static CoreState Snapshot => new() { Version = CoreClient.ExpectedVersion, Protocol = CoreClient.ExpectedProtocol, ProcessId = 42,
        Videos = [@"C:\wallpapers\a.mp4", @"C:\wallpapers\b.mp4"], Active = @"C:\wallpapers\a.mp4",
        VideoSettings = [new() { Fit = 1, Muted = true, Volume = 100, Speed = 100, Pinned = true, Favorite = false }, new() { Fit = 2, Muted = false, Volume = 45, Speed = 125, Pinned = false, Favorite = true }],
        Folders = [new() { Path = @"C:\wallpapers", Available = true, VideoCount = 2 }],
        StandaloneFiles = [@"C:\wallpapers\a.mp4"], StandaloneFileStates = [true],
        Excluded = [@"C:\wallpapers\hidden.mp4"] };

    [TestMethod]
    public void PerWallpaperSettingsRemainPairedWithTheirVideoPaths()
    {
        var state = CoreClient.ValidateState(Snapshot, 42);
        Assert.AreEqual(1, state.VideoSettings[0].Fit);
        Assert.IsTrue(state.VideoSettings[0].Muted);
        Assert.AreEqual(100, state.VideoSettings[0].Volume);
        Assert.AreEqual(100, state.VideoSettings[0].Speed);
        Assert.IsTrue(state.VideoSettings[0].Pinned);
        Assert.IsFalse(state.VideoSettings[0].Favorite);
        Assert.AreEqual(2, state.VideoSettings[1].Fit);
        Assert.IsFalse(state.VideoSettings[1].Muted);
        Assert.AreEqual(45, state.VideoSettings[1].Volume);
        Assert.AreEqual(125, state.VideoSettings[1].Speed);
        Assert.IsFalse(state.VideoSettings[1].Pinned);
        Assert.IsTrue(state.VideoSettings[1].Favorite);
        Assert.HasCount(1, state.Folders);
        Assert.HasCount(1, state.StandaloneFiles);
        Assert.HasCount(1, state.StandaloneFileStates);
        Assert.IsTrue(state.StandaloneFileStates[0]);
        Assert.HasCount(1, state.Excluded);
    }

    [TestMethod]
    public void IncompleteOrInvalidWallpaperSettingsAreRejected()
    {
        foreach (var settings in new WallpaperPreferences[][]
        {
            [], [new()], [new(), new() { Fit = 3 }], [new(), new() { Volume = -1 }], [new(), new() { Volume = 101 }],
            [new(), new() { Speed = 49 }], [new(), new() { Speed = 201 }], [new(), null!]
        })
            Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { VideoSettings = settings }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { Volume = 101 }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { Speed = 250 }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { BatteryPolicy = -1 }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { BatteryPolicy = 3 }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { SlideshowInterval = -1 }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { SlideshowInterval = 1441 }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { SlideshowMode = 2 }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { Theme = -1 }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { Theme = 3 }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { StandaloneFileStates = [true, false] }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { Excluded = [@"relative\x.mp4"] }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with { Videos = [@"C:\wallpapers\a.mp4", @"C:\wallpapers\A.mp4"] }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with
        {
            Folders = [new() { Path = @"C:\a", Available = true }, new() { Path = @"c:\a\", Available = true }]
        }, 42));
        Assert.ThrowsExactly<IOException>(() => CoreClient.ValidateState(Snapshot with
        {
            Folders = [new() { Path = @"relative\dir", Available = true }]
        }, 42));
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
        Assert.AreEqual(100, state.VideoSettings[0].Volume);
        Assert.AreEqual(100, state.VideoSettings[0].Speed);
        Assert.AreEqual(1, state.VideoSettings[0].Fit);
        Assert.IsFalse(state.VideoSettings[1].Muted);
        Assert.AreEqual(45, state.VideoSettings[1].Volume);
        Assert.AreEqual(125, state.VideoSettings[1].Speed);
        Assert.AreEqual(2, state.VideoSettings[1].Fit);
        Assert.AreEqual(state.Videos[1], state.Active);
        Assert.IsFalse(state.Muted);
        Assert.AreEqual(45, state.Volume);
        Assert.AreEqual(125, state.Speed);
        Assert.AreEqual(2, state.Fit);
        Assert.AreEqual(2, state.BatteryPolicy);
        Assert.AreEqual(0, state.SlideshowInterval);
        Assert.AreEqual(0, state.SlideshowMode);
        Assert.AreEqual(0, state.Theme);
        Assert.IsTrue(state.MuteOnOtherAudio);
    }
}
