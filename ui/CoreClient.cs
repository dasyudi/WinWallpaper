using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text.Json;

namespace Wallpaper.UI;

public sealed record CoreState
{
    public int Protocol { get; init; }
    public uint ProcessId { get; init; }
    public string Version { get; init; } = "";
    public string Active { get; init; } = "";
    public string Status { get; init; } = "";
    public string Error { get; init; } = "";
    public bool Running { get; init; }
    public bool ResourcesReleased { get; init; }
    public bool ManualPaused { get; init; }
    public bool Muted { get; init; } = true;
    public bool PauseFullscreen { get; init; } = true;
    public bool ReleaseOnCover { get; init; }
    public bool Startup { get; init; }
    public int Fit { get; init; }
    public string[] Videos { get; init; } = [];
}

internal sealed class CoreCommandException(CoreState state) : IOException(
    string.IsNullOrEmpty(state.Error) ? "播放器未接受此操作。" : state.Error)
{
    public CoreState State { get; } = state;
}

internal sealed class CoreClient
{
    private const uint SnapshotMessage = 0x8008;
    private const uint QuitMessage = 0x8007;
    private const nuint CopyDataTag = 0x514A0002;
    private const int MaxCommandBytes = 8 * 1024 * 1024;
    private const int MaxSnapshotBytes = 16 * 1024 * 1024;
    internal static string ExpectedVersion => typeof(CoreClient).Assembly.GetName().Version!.ToString(3);
    private readonly SemaphoreSlim gate = new(1);
    private readonly string controllerClass;
    private readonly string directory;
    private readonly bool test;
    private bool connected;

    public CoreClient(string? testDirectory = null)
    {
        test = testDirectory is not null;
        controllerClass = test ? "Wallpaper.Controller.UITest" : "Wallpaper.Controller";
        directory = testDirectory ?? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "DynamicWallpaper");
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
                if (string.IsNullOrEmpty(command) || arguments.Length > 100 ||
                    new[] { command }.Concat(arguments).Any(value => string.IsNullOrEmpty(value) ||
                        value.Length > 32767 || value.Any(char.IsControl)))
                    throw new ArgumentException("命令参数无效。");
                var window = EnsureCore();
                // Check compatibility before sending any operation to an older running core.
                _ = ReadLocked(window);
                var message = string.Join('\n', new[] { command }.Concat(arguments));
                var bytes = checked((message.Length + 1) * 2);
                if (bytes > MaxCommandBytes) throw new ArgumentException("一次导入的内容过多。");
                var data = Marshal.StringToHGlobalUni(message);
                nuint accepted;
                try
                {
                    var packet = new CopyData { Tag = CopyDataTag, Bytes = bytes, Data = data };
                    if (SendMessageTimeout(window, 0x004A, 0, ref packet, 0x0002, 5000, out accepted) == 0)
                        throw new IOException("播放器未响应，请稍后重试。");
                }
                finally { Marshal.FreeHGlobal(data); }
                var state = ReadLocked(window);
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

    private CoreState ReadLocked(nint window = 0)
    {
        if (window == 0) window = EnsureCore();
        if (SendMessageTimeout(window, SnapshotMessage, 0, 0, 0x0002, 5000, out var result) == 0 || result != 1)
            throw new IOException("无法读取播放器状态，请重新打开 WinWallpaper。");
        using var file = new FileStream(Path.Combine(directory, "status.json"), FileMode.Open, FileAccess.Read, FileShare.Read);
        if (file.Length is <= 0 or > MaxSnapshotBytes) throw new IOException("播放器状态文件大小无效。");
        var state = JsonSerializer.Deserialize<CoreState>(file) ?? throw new IOException("播放器状态不可用。");
        GetWindowThreadProcessId(window, out var processId);
        return ValidateState(state, processId);
    }

    internal static CoreState ValidateState(CoreState state, uint processId)
    {
        if (state.Version != ExpectedVersion)
            throw new IOException($"正在运行的播放器版本为 {state.Version}，当前界面版本为 {ExpectedVersion}。请从托盘退出旧版本，再打开当前版本。");
        if (state.Protocol != 1 || processId == 0 || state.ProcessId != processId)
            throw new IOException("播放器状态与当前进程不匹配，请重新打开 WinWallpaper。");
        static bool ValidPath(string? path) => !string.IsNullOrEmpty(path) && path.Length <= 32767 &&
            !path.Any(char.IsControl) && Path.IsPathFullyQualified(path);
        if (state.Videos is null || state.Videos.Length > 100 || state.Videos.Any(path => !ValidPath(path)) ||
            state.Active is null || state.Status is null || state.Error is null || state.Fit is < 0 or > 2)
            throw new IOException("播放器状态包含无效数据。");
        var paths = state.Videos.Select(Path.GetFullPath).Distinct(StringComparer.OrdinalIgnoreCase).ToArray();
        if (state.Active.Length > 0 && (!ValidPath(state.Active) ||
            !paths.Contains(Path.GetFullPath(state.Active), StringComparer.OrdinalIgnoreCase)))
            throw new IOException("播放器的当前视频不在视频库中。");
        return state with { Videos = paths, Active = state.Active.Length == 0 ? "" : Path.GetFullPath(state.Active) };
    }

    private nint EnsureCore()
    {
        var window = FindWindow(controllerClass, null);
        if (window != 0)
        {
            connected = true;
            return window;
        }
        if (connected) throw new IOException("播放器已退出，请重新打开 WinWallpaper。");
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
