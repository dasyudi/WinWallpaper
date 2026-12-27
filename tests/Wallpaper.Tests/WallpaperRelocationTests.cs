using System.Security.AccessControl;
using System.Security.Principal;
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

    [TestMethod]
    public void ScanSkipsInaccessibleSubfoldersAndRejectsMissingRoot()
    {
        var workspace = Directory.CreateTempSubdirectory();
        DirectoryInfo? restricted = null;
        FileSystemAccessRule? denyRule = null;
        try
        {
            string Old(string name) => Path.Combine(workspace.FullName, "old", name);
            Assert.ThrowsExactly<DirectoryNotFoundException>(() =>
                WallpaperRelocation.Scan(Path.Combine(workspace.FullName, "missing-root"), [Old("a.mp4")], CancellationToken.None));

            if (!OperatingSystem.IsWindows()) return;
            var root = workspace.CreateSubdirectory("new");
            var accessible = root.CreateSubdirectory("accessible");
            var expected = Path.Combine(accessible.FullName, "recovered.mp4");
            File.WriteAllBytes(expected, []);

            restricted = root.CreateSubdirectory("restricted");
            File.WriteAllBytes(Path.Combine(restricted.FullName, "hidden.mp4"), []);
            var user = WindowsIdentity.GetCurrent().User;
            Assert.IsNotNull(user);
            denyRule = new FileSystemAccessRule(user, FileSystemRights.ListDirectory | FileSystemRights.ReadData,
                InheritanceFlags.ContainerInherit | InheritanceFlags.ObjectInherit, PropagationFlags.None, AccessControlType.Deny);
            var security = restricted.GetAccessControl();
            security.AddAccessRule(denyRule);
            restricted.SetAccessControl(security);

            var plan = WallpaperRelocation.Scan(root.FullName, [Old("recovered.mp4"), Old("hidden.mp4")], CancellationToken.None);
            CollectionAssert.AreEqual(new[] { Old("recovered.mp4"), expected }, plan.Arguments);
            Assert.AreEqual(1, plan.NotFound);
        }
        finally
        {
            if (OperatingSystem.IsWindows() && restricted is { Exists: true } && denyRule is not null)
            {
                var security = restricted.GetAccessControl();
                security.RemoveAccessRuleSpecific(denyRule);
                restricted.SetAccessControl(security);
            }
            workspace.Delete(recursive: true);
        }
    }

    [TestMethod]
    public void ReparseTagFilterDistinguishesLinksFromCloudFolders()
    {
        Assert.IsTrue(WallpaperRelocation.IsNameSurrogateReparseTag(0xA0000003u)); // IO_REPARSE_TAG_SYMLINK
        Assert.IsTrue(WallpaperRelocation.IsNameSurrogateReparseTag(0xA000000Cu)); // IO_REPARSE_TAG_MOUNT_POINT
        Assert.IsFalse(WallpaperRelocation.IsNameSurrogateReparseTag(0x9000001Au)); // IO_REPARSE_TAG_CLOUD
        Assert.IsFalse(WallpaperRelocation.IsNameSurrogateReparseTag(0x9000101Au)); // IO_REPARSE_TAG_CLOUD_1
        Assert.IsFalse(WallpaperRelocation.IsNameSurrogateReparseTag(0u));
        var workspace = Directory.CreateTempSubdirectory();
        try
        {
            Assert.IsFalse(WallpaperRelocation.IsLinkReparsePoint(workspace.FullName));
        }
        finally { workspace.Delete(recursive: true); }
    }
}
