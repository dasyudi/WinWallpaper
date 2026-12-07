using System.Reflection.Metadata;
using System.Diagnostics;
using System.Reflection.PortableExecutable;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Xml.Linq;

namespace Wallpaper.Tests;

[TestClass]
public sealed class PortablePackageTests
{
    private static string Root
    {
        get
        {
            var directory = new DirectoryInfo(AppContext.BaseDirectory);
            while (directory is not null && !File.Exists(Path.Combine(directory.FullName, "Wallpaper.Core.vcxproj"))) directory = directory.Parent;
            return directory?.FullName ?? throw new DirectoryNotFoundException("Repository root not found");
        }
    }
    private static string ApplicationDirectory => Path.Combine(Root, "build", "Release", "application");

    private static Dictionary<string, string[]> ReadAssemblies()
    {
        var references = new Dictionary<string, string[]>(StringComparer.OrdinalIgnoreCase);
        foreach (var file in Directory.EnumerateFiles(ApplicationDirectory, "*.dll"))
        {
            using var stream = File.OpenRead(file);
            using var pe = new PEReader(stream);
            if (!pe.HasMetadata) continue;
            var metadata = pe.GetMetadataReader();
            references.Add(metadata.GetString(metadata.GetAssemblyDefinition().Name),
                metadata.AssemblyReferences.Select(handle => metadata.GetString(metadata.GetAssemblyReference(handle).Name)).ToArray());
        }
        return references;
    }

    private static HashSet<string> RequiredAssemblies(Dictionary<string, string[]> assemblies)
    {
        var framework = Directory.EnumerateFiles(RuntimeEnvironment.GetRuntimeDirectory(), "*.dll")
            .Select(Path.GetFileNameWithoutExtension).ToHashSet(StringComparer.OrdinalIgnoreCase);
        var visited = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var pending = new Queue<string>(["WinWallpaper"]);
        while (pending.TryDequeue(out var name))
        {
            if (!visited.Add(name)) continue;
            foreach (var reference in assemblies[name])
            {
                if (assemblies.ContainsKey(reference)) pending.Enqueue(reference);
                else if (!framework.Contains(reference)) throw new FileNotFoundException($"Missing managed runtime dependency: {reference}");
            }
        }
        return visited;
    }

    [TestMethod]
    public void PackageContainsOnlyReviewedRuntimeFilesAndCompleteDependencyManifest()
    {
        var expected = XDocument.Load(Path.Combine(Root, "ui", "PortableRuntime.targets")).Descendants("PortableRuntimeFile")
            .SelectMany(item => item.Attribute("Include")!.Value.Split(';')).ToHashSet(StringComparer.OrdinalIgnoreCase);
        var actual = Directory.EnumerateFiles(ApplicationDirectory).Select(path => Path.GetFileName(path)!).ToHashSet(StringComparer.OrdinalIgnoreCase);
        Assert.IsFalse(Directory.EnumerateDirectories(ApplicationDirectory).Any(), "Unexpected subdirectories must not be published");
        Assert.IsTrue(expected.SetEquals(actual), $"Unexpected: {string.Join(',', actual.Except(expected))}; missing: {string.Join(',', expected.Except(actual))}");
        var version = XDocument.Load(Path.Combine(Root, "ui", "Wallpaper.UI.csproj")).Descendants("Version").Single().Value;
        foreach (var name in new[] { "WinWallpaper.exe", "WinWallpaper.Core.exe" })
            Assert.AreEqual(version, FileVersionInfo.GetVersionInfo(Path.Combine(ApplicationDirectory, name)).ProductVersion!.Split('+')[0], $"Stale or incorrectly renamed executable: {name}");
        using var deps = JsonDocument.Parse(File.ReadAllText(Path.Combine(ApplicationDirectory, "WinWallpaper.deps.json")));
        var target = deps.RootElement.GetProperty("targets").GetProperty(deps.RootElement.GetProperty("runtimeTarget").GetProperty("name").GetString()!);
        foreach (var library in target.EnumerateObject())
            foreach (var kind in new[] { "runtime", "native", "runtimeTargets" })
                if (library.Value.TryGetProperty(kind, out var assets))
                    foreach (var asset in assets.EnumerateObject())
                        CollectionAssert.Contains(actual.ToArray(), Path.GetFileName(asset.Name), $"Manifest references missing or unreviewed file: {asset.Name}");
    }

    [TestMethod]
    public void EveryPublishedManagedAssemblyIsReachableAndItsReferencesArePresent()
    {
        var assemblies = ReadAssemblies();
        Assert.IsTrue(RequiredAssemblies(assemblies).SetEquals(assemblies.Keys), "Unreferenced managed assemblies must not be published");
    }

    [TestMethod]
    public void DependencyCheckRejectsMissingWinUIInsteadOfSilentlyAcceptingAnIncompletePackage()
    {
        var assemblies = ReadAssemblies();
        assemblies.Remove("Microsoft.WinUI");
        Assert.ThrowsExactly<FileNotFoundException>(() => RequiredAssemblies(assemblies));
    }
}
