using System.Runtime.InteropServices;

namespace Wallpaper.UI;

internal sealed record RelocationPlan(string[] Arguments, int Ambiguous, int NotFound, int AlreadyImported, int Unavailable);

internal static class WallpaperRelocation
{
    internal static bool IsNameSurrogateReparseTag(uint reparseTag) =>
        reparseTag != 0 && (reparseTag & 0x20000000u) != 0;

    internal static bool IsLinkReparsePoint(string path)
    {
        if (string.IsNullOrEmpty(path)) return false;
        FileAttributes attributes;
        try { attributes = File.GetAttributes(path); }
        catch (Exception) { return false; }
        if ((attributes & FileAttributes.ReparsePoint) == 0) return false;
        var trimmed = path.Length > 3 ? path.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar) : path;
        var handle = FindFirstFileW(trimmed, out var findData);
        if (handle != InvalidHandleValue)
        {
            FindClose(handle);
            return IsNameSurrogateReparseTag(findData.dwReserved0);
        }
        try
        {
            var info = (attributes & FileAttributes.Directory) != 0
                ? (FileSystemInfo)new DirectoryInfo(path)
                : new FileInfo(path);
            return info.LinkTarget is not null;
        }
        catch (Exception) { return true; }
    }

    private static IEnumerable<string> EnumerateFilesSkippingLinks(string root, CancellationToken token)
    {
        var pending = new Stack<string>();
        pending.Push(root);
        while (pending.Count > 0)
        {
            token.ThrowIfCancellationRequested();
            var current = pending.Pop();
            IEnumerable<string> files;
            try { files = Directory.EnumerateFiles(current); }
            catch (UnauthorizedAccessException) { continue; }
            catch (DirectoryNotFoundException) { continue; }
            catch (IOException) { continue; }
            foreach (var file in files)
            {
                token.ThrowIfCancellationRequested();
                yield return file;
            }
            IEnumerable<string> subdirectories;
            try { subdirectories = Directory.EnumerateDirectories(current); }
            catch (UnauthorizedAccessException) { continue; }
            catch (DirectoryNotFoundException) { continue; }
            catch (IOException) { continue; }
            foreach (var subdirectory in subdirectories)
            {
                token.ThrowIfCancellationRequested();
                if (!IsLinkReparsePoint(subdirectory))
                    pending.Push(subdirectory);
            }
        }
    }

    internal static (int Missing, int Unavailable) CountMissing(string[] library, CancellationToken token)
    {
        int missing = 0, unavailable = 0;
        foreach (var path in library)
        {
            token.ThrowIfCancellationRequested();
            try
            {
                if ((File.GetAttributes(path) & FileAttributes.Directory) != 0) ++missing;
            }
            catch (FileNotFoundException) { ++missing; }
            catch (DirectoryNotFoundException) { ++missing; }
            catch (UnauthorizedAccessException) { ++unavailable; }
            catch (IOException) { ++unavailable; }
        }
        return (missing, unavailable);
    }

    internal static RelocationPlan Scan(string root, string[] library, CancellationToken token)
    {
        // Confirm the chosen root folder itself exists and is readable before skipping restricted subdirectories.
        using (var rootProbe = Directory.EnumerateFileSystemEntries(root).GetEnumerator())
            _ = rootProbe.MoveNext();

        var comparer = StringComparer.OrdinalIgnoreCase;
        var imported = library.ToHashSet(comparer);
        var missingPaths = new List<string>();
        var unavailable = 0;
        foreach (var path in library)
        {
            token.ThrowIfCancellationRequested();
            try
            {
                if ((File.GetAttributes(path) & FileAttributes.Directory) != 0) missingPaths.Add(path);
            }
            catch (FileNotFoundException) { missingPaths.Add(path); }
            catch (DirectoryNotFoundException) { missingPaths.Add(path); }
            catch (UnauthorizedAccessException) { ++unavailable; }
            catch (IOException) { ++unavailable; }
        }

        var missing = missingPaths.ToLookup(path => Path.GetFileName(path)!, comparer);
        var matches = missing.Where(group => group.Count() == 1)
            .ToDictionary(group => group.Key, _ => (string?)null, comparer);
        var duplicates = new HashSet<string>(comparer);
        if (matches.Count > 0)
        {
            foreach (var path in EnumerateFilesSkippingLinks(root, token))
            {
                token.ThrowIfCancellationRequested();
                var name = Path.GetFileName(path);
                if (!matches.TryGetValue(name, out var existing)) continue;
                if (existing is null) matches[name] = path;
                else duplicates.Add(name);
            }
        }

        var arguments = new List<string>();
        int ambiguous = 0, notFound = 0, alreadyImported = 0;
        foreach (var group in missing)
        {
            if (group.Count() != 1 || duplicates.Contains(group.Key)) ambiguous += group.Count();
            else if (matches[group.Key] is not { } match) ++notFound;
            else if (imported.Contains(match)) ++alreadyImported;
            else
            {
                arguments.Add(group.Single());
                arguments.Add(match);
            }
        }
        return new(arguments.ToArray(), ambiguous, notFound, alreadyImported, unavailable);
    }

    private static readonly nint InvalidHandleValue = new(-1);

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    internal struct Win32FindData
    {
        public uint dwFileAttributes;
        public uint ftCreationTimeLow;
        public uint ftCreationTimeHigh;
        public uint ftLastAccessTimeLow;
        public uint ftLastAccessTimeHigh;
        public uint ftLastWriteTimeLow;
        public uint ftLastWriteTimeHigh;
        public uint nFileSizeHigh;
        public uint nFileSizeLow;
        public uint dwReserved0;
        public uint dwReserved1;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)]
        public string cFileName;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 14)]
        public string cAlternateFileName;
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern nint FindFirstFileW(string lpFileName, out Win32FindData lpFindFileData);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool FindClose(nint hFindFile);
}
