using Microsoft.UI.Xaml;
using System.Runtime.InteropServices;

namespace Wallpaper.UI;

public partial class App : Application
{
    private Window? window;
    private Mutex? instance;
    public App()
    {
        InitializeComponent();
        DebugSettings.XamlResourceReferenceFailed += (_, args) =>
        {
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
                var existing = FindWindow("WinUIDesktopWin32WindowClass", "WinWallpaper");
                if (existing != 0) { ShowWindow(existing, IsIconic(existing) ? 9 : 5); SetForegroundWindow(existing); }
                Exit();
                return;
            }
        }
        window = new MainWindow(test);
        if (test?.PackageOnly == true) _ = ((MainWindow)window).RunPackageCheckAsync(test);
        else window.Activate();
    }
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern nint FindWindow(string className, string title);
    [DllImport("user32.dll")] private static extern bool ShowWindow(nint window, int command);
    [DllImport("user32.dll")] private static extern bool IsIconic(nint window);
    [DllImport("user32.dll")] private static extern bool SetForegroundWindow(nint window);
}
