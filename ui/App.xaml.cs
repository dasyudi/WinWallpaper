using Microsoft.UI.Xaml;
using System.Runtime.InteropServices;

namespace Wallpaper.UI;

public partial class App : Application
{
    private Window? window;
    private Mutex? instance;
    internal static int ResourceFailureCount { get; private set; }
    public App()
    {
        InitializeComponent();
        DebugSettings.XamlResourceReferenceFailed += (_, args) =>
        {
            ResourceFailureCount++;
            var folder = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "DynamicWallpaper");
            Directory.CreateDirectory(folder);
            File.AppendAllText(Path.Combine(folder, "ui-resource.log"), args.Message + Environment.NewLine);
        };
        UnhandledException += (_, args) =>
        {
            var directory = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "DynamicWallpaper");
            Directory.CreateDirectory(directory);
            var details = string.Join(Environment.NewLine, args.Exception.Data.Cast<System.Collections.DictionaryEntry>().Select(item => $"{item.Key}: {item.Value}"));
            File.WriteAllText(Path.Combine(directory, "ui-error.log"), args.Exception + Environment.NewLine + details + Environment.NewLine + args.Message);
        };
    }
    protected override void OnLaunched(LaunchActivatedEventArgs args)
    {
        var arguments = Environment.GetCommandLineArgs();
        UiTestOptions? test = null;
        if (arguments.Length == 4 && arguments[1] is "--ui-test" or "--package-check")
            test = new UiTestOptions(Path.GetFullPath(arguments[2]), Path.GetFullPath(arguments[3]), arguments[1] == "--package-check");
        if (test is null)
        {
            instance = new Mutex(true, "Local\\DynamicWallpaper.UI", out var first);
            if (!first)
            {
                var existing = FindExistingWindow();
                if (existing != 0) { ShowWindow(existing, IsIconic(existing) ? 9 : 5); SetForegroundWindow(existing); }
                Exit();
                return;
            }
        }
        window = new MainWindow(test);
        if (test?.PackageOnly == true) _ = ((MainWindow)window).RunPackageCheckAsync(test);
        else window.Activate();
    }

    private static nint FindExistingWindow()
    {
        var currentPath = Environment.ProcessPath;
        if (string.IsNullOrEmpty(currentPath)) return 0;
        nint match = 0;
        var classBuffer = new char[64];
        var titleBuffer = new char[64];
        var pathBuffer = new char[32768];
        EnumWindows((candidate, _) =>
        {
            var classLength = GetClassName(candidate, classBuffer, classBuffer.Length);
            if (!new ReadOnlySpan<char>(classBuffer, 0, classLength).SequenceEqual("WinUIDesktopWin32WindowClass"))
                return true;
            var titleLength = GetWindowText(candidate, titleBuffer, titleBuffer.Length);
            if (!new ReadOnlySpan<char>(titleBuffer, 0, titleLength).SequenceEqual("WinWallpaper"))
                return true;
            if (GetWindowThreadProcessId(candidate, out var pid) == 0 || pid == 0) return true;
            var handle = OpenProcess(0x1000, false, pid);
            if (handle == 0) return true;
            try
            {
                var capacity = pathBuffer.Length;
                if (!QueryFullProcessImageName(handle, 0, pathBuffer, ref capacity) || capacity <= 0) return true;
                if (!new ReadOnlySpan<char>(pathBuffer, 0, capacity).Equals(currentPath, StringComparison.OrdinalIgnoreCase))
                    return true;
                match = candidate;
                return false;
            }
            finally { CloseHandle(handle); }
        }, 0);
        return match;
    }

    private delegate bool EnumWindowsProc(nint window, nint param);
    [DllImport("user32.dll")] private static extern bool EnumWindows(EnumWindowsProc callback, nint param);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern int GetClassName(nint window, [Out] char[] className, int maxCount);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern int GetWindowText(nint window, [Out] char[] text, int maxCount);
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(nint window, out uint processId);
    [DllImport("kernel32.dll")] private static extern nint OpenProcess(uint desiredAccess, bool inheritHandle, uint processId);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] private static extern bool QueryFullProcessImageName(nint process, uint flags, [Out] char[] exeName, ref int size);
    [DllImport("kernel32.dll")] private static extern bool CloseHandle(nint handle);
    [DllImport("user32.dll")] private static extern bool ShowWindow(nint window, int command);
    [DllImport("user32.dll")] private static extern bool IsIconic(nint window);
    [DllImport("user32.dll")] private static extern bool SetForegroundWindow(nint window);
}
