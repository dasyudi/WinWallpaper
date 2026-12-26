using Wallpaper.UI;

namespace Wallpaper.Tests;

[TestClass]
public sealed class WallpaperRelocationTests
{
    [TestMethod]
    public void ScanRepairsOnlyUniqueMissingNamesAcrossSubfolders()
    {
        var workspace = Directory.CreateTempSubdirectory();
        try
        {
            string Old(string name) => Path.Combine(workspace.FullName, "old", name);
            var root = workspace.CreateSubdirectory("new").FullName;
            var subfolder = Directory.CreateDirectory(Path.Combine(root, "nested")).FullName;
            string Create(string directory, string name)
            {
                var path = Path.Combine(directory, name);
                File.WriteAllBytes(path, []);
                return path;
            }

            var video = Create(subfolder, "WALLPAPER.MP4");
            var image = Create(root, "风景.png");
            var imported = Create(subfolder, "imported.png");
            Create(root, "duplicate.mp4");
            Create(subfolder, "DUPLICATE.MP4");
            Create(root, "two-missing.png");
            var library = new[]
            {
                Old("wallpaper.mp4"), Old("风景.png"), Old("duplicate.mp4"), Old("two-missing.png"),
                Old(Path.Combine("another-folder", "two-missing.png")), Old("absent.mp4"), Old("imported.png"), imported
            };
            var plan = WallpaperRelocation.Scan(root, library, CancellationToken.None);

            CollectionAssert.AreEqual(new[] { Old("wallpaper.mp4"), video, Old("风景.png"), image }, plan.Arguments);
            Assert.AreEqual(3, plan.Ambiguous);
            Assert.AreEqual(1, plan.NotFound);
            Assert.AreEqual(1, plan.AlreadyImported);

            var (missingCount, unavailableCount) = WallpaperRelocation.CountMissing([imported, Old("absent.mp4")], CancellationToken.None);
            Assert.AreEqual(1, missingCount);
            Assert.AreEqual(0, unavailableCount);
            var validOnly = WallpaperRelocation.CountMissing([imported], CancellationToken.None);
            Assert.AreEqual((0, 0), validOnly);
        }
        finally { workspace.Delete(recursive: true); }
    }
}
