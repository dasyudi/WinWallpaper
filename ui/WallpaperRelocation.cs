namespace Wallpaper.UI;

internal sealed record RelocationPlan(string[] Arguments, int Ambiguous, int NotFound, int AlreadyImported, int Unavailable);

internal static class WallpaperRelocation
{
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
            var options = new EnumerationOptions { RecurseSubdirectories = true,
                AttributesToSkip = FileAttributes.ReparsePoint, IgnoreInaccessible = true };
            foreach (var path in Directory.EnumerateFiles(root, "*", options))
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
}
