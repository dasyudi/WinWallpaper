using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.Storage.Pickers;

namespace Wallpaper.UI;

public sealed partial class MainWindow
{
    private bool repairingPaths;

    private async void RepairPaths_Click(object sender, RoutedEventArgs args)
    {
        repairingPaths = true;
        RepairPathsButton.IsEnabled = false;
        try
        {
            var picker = new FolderPicker();
            picker.FileTypeFilter.Add("*");
            WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(this));
            var folder = await picker.PickSingleFolderAsync();
            if (closing || folder is null) return;
            if (string.IsNullOrEmpty(folder.Path))
            {
                ShowError("请选择一个可访问的文件夹。");
                return;
            }

            ImportBar.Title = "正在查找缺失的壁纸…";
            ImportBar.Message = "";
            ImportBar.Severity = InfoBarSeverity.Informational;
            ImportBar.IsOpen = true;
            var token = thumbnailLifetime.Token;
            var paths = state.Videos;
            var root = folder.Path;
            var plan = await Task.Run(() => WallpaperRelocation.Scan(root, paths, token), token);
            if (closing) return;
            if (plan.Arguments.Length > 0)
                ApplyState(await core.SendAsync("relocate-batch", plan.Arguments));
            if (closing) return;

            var reasons = new List<string>();
            if (plan.Ambiguous > 0) reasons.Add($"同名冲突 {plan.Ambiguous} 个");
            if (plan.NotFound > 0) reasons.Add($"未找到 {plan.NotFound} 个");
            if (plan.AlreadyImported > 0) reasons.Add($"目标已在壁纸库中 {plan.AlreadyImported} 个");
            if (plan.Unavailable > 0) reasons.Add($"原路径无法检查 {plan.Unavailable} 个");
            var repaired = plan.Arguments.Length / 2;
            ImportBar.Title = repaired > 0 ? $"已修复 {repaired} 个壁纸路径" :
                reasons.Count > 0 ? "没有可自动修复的路径" : "没有需要修复的路径";
            ImportBar.Message = string.Join("，", reasons);
            ImportBar.Severity = reasons.Count > 0 ? InfoBarSeverity.Warning : InfoBarSeverity.Success;
            ImportBar.IsOpen = true;
        }
        catch (OperationCanceledException) when (closing) { }
        catch (CoreCommandException error)
        {
            if (closing) return;
            ImportBar.IsOpen = false;
            ApplyState(error.State);
            ShowCoreError(error.State, error.Message);
        }
        catch (Exception error)
        {
            if (closing) return;
            ImportBar.IsOpen = false;
            ShowError(error.Message);
        }
        finally
        {
            repairingPaths = false;
            if (!closing) RepairPathsButton.IsEnabled = state.Videos.Length > 0;
        }
    }
}
