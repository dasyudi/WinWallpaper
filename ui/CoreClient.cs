using System.Diagnostics;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text.Json;

namespace Wallpaper.UI;

public sealed record ImportReport
{
    public int Added { get; init; }
    public int Duplicate { get; init; }
    public int Unavailable { get; init; }
    public int Invalid { get; init; }
    public int Full { get; init; }
    public int FoldersAdded { get; init; }
    public int Truncated { get; init; }
}

public sealed record FolderSource
{
    public string Path { get; init; } = "";
    public bool Available { get; init; }
    public int VideoCount { get; init; }
}

public sealed record WallpaperPreferences
{
    public bool Muted { get; init; } = true;
    public int Volume { get; init; } = 100;
    public int Fit { get; init; }
    public int Speed { get; init; } = 100;
    public bool Pinned { get; init; }
    public bool Favorite { get; init; }
}

public sealed record CoreState
{
    public ulong Revision { get; init; }
    public int Protocol { get; init; }
    public uint ProcessId { get; init; }
    public string Version { get; init; } = "";
    public string Active { get; init; } = "";
    public string PendingVideo { get; init; } = "";
    public string Status { get; init; } = "";
    public string Error { get; init; } = "";
    public string ErrorVideo { get; init; } = "";
    public bool ErrorVideoMissing { get; init; }
    public ImportReport Import { get; init; } = new();
    public bool Running { get; init; }
    public bool ResourcesReleased { get; init; }
    public bool ManualPaused { get; init; }
    public bool Muted { get; init; } = true;
    public int Volume { get; init; } = 100;
    public int Speed { get; init; } = 100;
    public bool PauseFullscreen { get; init; } = true;
    public bool ReleaseOnCover { get; init; }
    public int BatteryPolicy { get; init; } = 2;
    public bool MuteOnOtherAudio { get; init; } = true;
    public bool MutedByOtherAudio { get; init; }
    public int SlideshowInterval { get; init; }
    public int SlideshowMode { get; init; }
    public int Theme { get; init; }
    public int LibraryTruncated { get; init; }
    public bool Startup { get; init; }
    public bool StartupNeedsUpdate { get; init; }
    public int Fit { get; init; }
    public string[] Videos { get; init; } = [];
    public WallpaperPreferences[] VideoSettings { get; init; } = [];
    public FolderSource[] Folders { get; init; } = [];
    public string[] StandaloneFiles { get; init; } = [];
    public bool[] StandaloneFileStates { get; init; } = [];
    public string[] Excluded { get; init; } = [];
}

internal sealed class CoreCommandException(CoreState state) : IOException(
    string.IsNullOrEmpty(state.Error) ? "播放器未接受此操作。" : state.Error)
{
    public CoreState State { get; } = state;
}

internal sealed class CoreDisconnectedException(string message) : IOException(message);

internal sealed class CoreClient
{
    private const uint SnapshotMessage = 0x8008;
    private const uint QuitMessage = 0x8007;
    private const nuint CopyDataTag = 0x514A0002;
    private const int MaxCommandBytes = 8 * 1024 * 1024;
    private const int MaxSnapshotBytes = 16 * 1024 * 1024;
    internal const int ExpectedProtocol = 8;
    internal const int MaxVideos = 500;
    internal const int MaxFolders = 50;
    internal const int MaxExcluded = 2000;
    internal const int MinSpeed = 50;
    internal const int MaxSpeed = 200;
    internal const int MaxSlideshowInterval = 1440;
    internal static string ExpectedVersion { get; } =
        typeof(CoreClient).Assembly.GetCustomAttribute<AssemblyInformationalVersionAttribute>()
            ?.InformationalVersion.Split('+')[0]
        ?? typeof(CoreClient).Assembly.GetName().Version!.ToString(3);
    private readonly SemaphoreSlim gate = new(1);
    private readonly string controllerClass;
    private readonly string directory;
    private readonly bool test;
    private bool connected;
    private nint cachedWindow;
    private nuint cachedRevision;
    private CoreState? cachedState;

    public CoreClient(string? testDirectory = null)
    {
        test = testDirectory is not null;
        controllerClass = test ? "Wallpaper.Controller.UITest" : "Wallpaper.Controller";
        directory = testDirectory ?? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "DynamicWallpaper");
    }

    internal void ResetConnection()
    {
        connected = false;
        cachedWindow = 0;
        cachedRevision = 0;
        cachedState = null;
    }

    public async Task<CoreState> ReadAsync()
    {
        await gate.WaitAsync();
        try { return await Task.Run(() => ReadLocked()); }
        finally { gate.Release(); }
    }

    public async Task<CoreState> SendAsync(string command, params string[] arguments)
    {
        await gate.WaitAsync();
        try
        {
            return await Task.Run(() =>
            {
                var maxArguments = command == "relocate-batch" ? MaxVideos * 2 :
                    command == "add-folders" ? MaxFolders : MaxVideos;
                if (string.IsNullOrEmpty(command) || arguments.Length > maxArguments ||
                    new[] { command }.Concat(arguments).Any(value => string.IsNullOrEmpty(value) ||
                        value.Length > 32767 || value.Any(char.IsControl)))
                    throw new ArgumentException("命令参数无效。");
                var window = EnsureCore();
                // Check compatibility before sending any operation to an older running core.
                _ = ReadLocked(window, allowCached: true);
                var message = string.Join('\n', new[] { command }.Concat(arguments));
                var bytes = checked((message.Length + 1) * 2);
                if (bytes > MaxCommandBytes) throw new ArgumentException("单次操作的内容过多。");
                var data = Marshal.StringToHGlobalUni(message);
                nuint accepted;
                try
                {
                    var packet = new CopyData { Tag = CopyDataTag, Bytes = bytes, Data = data };
                    if (SendMessageTimeout(window, 0x004A, 0, ref packet, 0x0002, 5000, out accepted) == 0)
                        throw new IOException("播放器未响应，请稍后重试。");
                }
                finally { Marshal.FreeHGlobal(data); }
                var state = ReadLocked(window, allowCached: false);
                if (accepted != 1) throw new CoreCommandException(state);
                return state;
            });
        }
        finally { gate.Release(); }
    }

    public void QuitTestCore()
    {
        if (test && FindWindow(controllerClass, null) is var window && window != 0) PostMessage(window, QuitMessage, 0, 0);
    }

    private CoreState ReadLocked(nint window = 0, bool allowCached = true)
    {
        if (window == 0) window = EnsureCore();
        var knownRevision = allowCached && cachedState is not null && cachedWindow == window ? cachedRevision : 0;
        var checkFlag = knownRevision != 0 ? (nint)1 : 0;
        if (SendMessageTimeout(window, SnapshotMessage, knownRevision, checkFlag, 0x0002, 5000, out var result) == 0 ||
            (result != 1 && result != 2))
            throw new IOException("无法读取播放器状态，请重新打开 WinWallpaper。");
        if (result == 2 && knownRevision != 0 && cachedState is not null) return cachedState;
        var statusPath = Path.Combine(directory, "status.json");
        CoreState? state = null;
        for (var attempt = 0; attempt < 3; ++attempt)
        {
            try
            {
                using var file = new FileStream(statusPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                if (file.Length is <= 0 or > MaxSnapshotBytes) throw new IOException("播放器状态文件大小无效。");
                state = JsonSerializer.Deserialize<CoreState>(file) ?? throw new IOException("播放器状态不可用。");
                break;
            }
            catch (IOException) when (attempt < 2)
            {
                Thread.Sleep(30);
            }
            catch (JsonException) when (attempt < 2)
            {
                Thread.Sleep(30);
            }
        }
        if (state is null) throw new IOException("播放器状态不可用。");
        GetWindowThreadProcessId(window, out var processId);
        var validated = ValidateState(state, processId);
        cachedWindow = window;
        cachedRevision = (nuint)validated.Revision;
        cachedState = validated;
        return validated;
    }

    internal static CoreState ValidateState(CoreState state, uint processId)
    {
        if (state.Version != ExpectedVersion)
            throw new IOException($"正在运行的播放器版本为 {state.Version}，当前界面版本为 {ExpectedVersion}。请从托盘退出旧版本，再打开当前版本。");
        if (state.Protocol != ExpectedProtocol)
            throw new IOException("播放器与当前界面的通信版本不同。请从托盘退出旧版播放器，再打开当前版本。");
        if (processId == 0 || state.ProcessId != processId)
            throw new IOException("播放器状态与当前进程不匹配，请重新打开 WinWallpaper。");
        static bool ValidPath(string? path) => !string.IsNullOrEmpty(path) && path.Length <= 32767 &&
            !path.Any(char.IsControl) && Path.IsPathFullyQualified(path);
        if (state.Videos is null || state.Videos.Length > MaxVideos || state.Videos.Any(path => !ValidPath(path)) ||
            state.Active is null || state.PendingVideo is null || state.Status is null || state.Error is null ||
            state.ErrorVideo is null || state.ErrorVideoMissing && state.ErrorVideo.Length == 0 ||
            state.Fit is < 0 or > 2 || state.Volume is < 0 or > 100 || state.Speed is < MinSpeed or > MaxSpeed ||
            state.BatteryPolicy is < 0 or > 2 ||
            state.SlideshowInterval is < 0 or > MaxSlideshowInterval ||
            state.SlideshowMode is < 0 or > 1 ||
            state.Theme is < 0 or > 2 ||
            state.LibraryTruncated < 0 ||
            state.StartupNeedsUpdate && !state.Startup ||
            state.Import is null || new[] { state.Import.Added, state.Import.Duplicate, state.Import.Unavailable,
                state.Import.Invalid, state.Import.Full }.Any(count => count is < 0 or > MaxVideos) ||
            state.Import.Truncated < 0 ||
            state.Import.FoldersAdded is < 0 or > MaxFolders)
            throw new IOException("播放器状态包含无效数据。");
        if (state.VideoSettings is null || state.VideoSettings.Length != state.Videos.Length ||
            state.VideoSettings.Any(item => item is null || item.Fit is < 0 or > 2 || item.Volume is < 0 or > 100 ||
                item.Speed is < MinSpeed or > MaxSpeed))
            throw new IOException("壁纸设置与壁纸库不匹配，请重新打开 WinWallpaper。");
        var paths = new string[state.Videos.Length];
        var pathSet = new HashSet<string>(paths.Length, StringComparer.OrdinalIgnoreCase);
        for (var i = 0; i < state.Videos.Length; ++i)
        {
            paths[i] = Path.GetFullPath(state.Videos[i]);
            if (!pathSet.Add(paths[i])) throw new IOException("壁纸库包含重复路径。");
        }
        static string NormalizeFolder(string path)
        {
            var full = Path.GetFullPath(path);
            return full.Length > 3 ? full.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar) : full;
        }
        if (state.Folders is null || state.Folders.Length > MaxFolders ||
            state.Folders.Any(folder => folder is null || !ValidPath(folder.Path) || folder.VideoCount < 0))
            throw new IOException("壁纸文件夹来源包含无效数据。");
        var folderPaths = new FolderSource[state.Folders.Length];
        var folderSet = new HashSet<string>(folderPaths.Length, StringComparer.OrdinalIgnoreCase);
        for (var i = 0; i < state.Folders.Length; ++i)
        {
            var normalized = NormalizeFolder(state.Folders[i].Path);
            if (!folderSet.Add(normalized)) throw new IOException("壁纸文件夹来源包含重复路径。");
            folderPaths[i] = state.Folders[i] with { Path = normalized };
        }
        if (state.StandaloneFiles is null || state.StandaloneFiles.Length > MaxVideos ||
            state.StandaloneFiles.Any(path => !ValidPath(path)))
            throw new IOException("单个壁纸来源包含无效数据。");
        var standalone = new string[state.StandaloneFiles.Length];
        var standaloneSet = new HashSet<string>(standalone.Length, StringComparer.OrdinalIgnoreCase);
        for (var i = 0; i < state.StandaloneFiles.Length; ++i)
        {
            standalone[i] = Path.GetFullPath(state.StandaloneFiles[i]);
            if (!standaloneSet.Add(standalone[i])) throw new IOException("单个壁纸来源包含重复路径。");
        }
        bool[] standaloneStates;
        if (state.StandaloneFileStates is null || state.StandaloneFileStates.Length == 0)
        {
            standaloneStates = Enumerable.Repeat(true, standalone.Length).ToArray();
        }
        else if (state.StandaloneFileStates.Length == standalone.Length)
        {
            standaloneStates = state.StandaloneFileStates;
        }
        else
        {
            throw new IOException("单个壁纸来源可用状态与列表不匹配。");
        }
        if (state.Excluded is null || state.Excluded.Length > MaxExcluded ||
            state.Excluded.Any(path => !ValidPath(path)))
            throw new IOException("已排除壁纸列表包含无效数据。");
        var excluded = new string[state.Excluded.Length];
        var excludedSet = new HashSet<string>(excluded.Length, StringComparer.OrdinalIgnoreCase);
        for (var i = 0; i < state.Excluded.Length; ++i)
        {
            excluded[i] = Path.GetFullPath(state.Excluded[i]);
            if (!excludedSet.Add(excluded[i])) throw new IOException("已排除壁纸列表包含重复路径。");
        }
        static string Normalize(string path) => path.Length == 0 ? "" : ValidPath(path) ? Path.GetFullPath(path) :
            throw new IOException("播放器状态包含无效的壁纸路径。");
        var active = Normalize(state.Active);
        var pending = Normalize(state.PendingVideo);
        if ((active.Length > 0 && !pathSet.Contains(active)) || (pending.Length > 0 && !pathSet.Contains(pending)))
            throw new IOException("当前壁纸不在壁纸库中。");
        return state with
        {
            Videos = paths, Active = active, PendingVideo = pending, ErrorVideo = Normalize(state.ErrorVideo),
            Folders = folderPaths, StandaloneFiles = standalone, StandaloneFileStates = standaloneStates,
            Excluded = excluded
        };
    }

    private nint EnsureCore()
    {
        var window = FindWindow(controllerClass, null);
        if (window != 0)
        {
            connected = true;
            return window;
        }
        if (connected) throw new CoreDisconnectedException("播放器已退出，请重新打开 WinWallpaper。");
        var executable = Path.Combine(AppContext.BaseDirectory, "WinWallpaper.Core.exe");
        if (!File.Exists(executable)) throw new FileNotFoundException("未找到播放器，请将便携包完整解压后运行。", executable);
        var start = new ProcessStartInfo(executable) { UseShellExecute = false, CreateNoWindow = true };
        start.ArgumentList.Add("--background");
        if (test) { start.ArgumentList.Add("--test-session"); start.ArgumentList.Add("--data-dir"); start.ArgumentList.Add(directory); }
        using var process = Process.Start(start) ?? throw new IOException("播放器启动失败。");
        var timeout = Stopwatch.StartNew();
        while (timeout.Elapsed < TimeSpan.FromSeconds(10))
        {
            window = FindWindow(controllerClass, null);
            if (window != 0) { connected = true; return window; }
            if (process.HasExited) throw new IOException("播放器启动失败，请检查解压目录。");
            Thread.Sleep(100);
        }
        throw new IOException("播放器启动超时，请稍后重试。");
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct CopyData { public nuint Tag; public int Bytes; public nint Data; }
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern nint FindWindow(string className, string? title);
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(nint window, out uint processId);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern nint SendMessageTimeout(nint window, uint message, nuint wparam, nint lparam, uint flags, uint timeout, out nuint result);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern nint SendMessageTimeout(nint window, uint message, nuint wparam, ref CopyData data, uint flags, uint timeout, out nuint result);
    [DllImport("user32.dll")] private static extern bool PostMessage(nint window, uint message, nuint wparam, nint lparam);
}
