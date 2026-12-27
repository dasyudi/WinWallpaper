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
            var token = thumbnailLifetime.Token;
            var beforeVideos = state.Videos.ToHashSet(StringComparer.OrdinalIgnoreCase);
            var beforeFolders = state.Folders.Select(folder => folder.Path).ToHashSet(StringComparer.OrdinalIgnoreCase);
            lastAutoRescanAt = DateTimeOffset.UtcNow;
            ApplyState(await core.SendAsync("rescan"));
            if (closing) return;
            _ = RefreshRecoveredThumbnailsAsync();

            var added = state.Videos.Count(path => !beforeVideos.Contains(path));
            var removed = beforeVideos.Count(path => !state.Videos.Contains(path, StringComparer.OrdinalIgnoreCase));
            var foldersUpdated = state.Folders.Any(folder => !beforeFolders.Contains(folder.Path));
            var unavailableFolders = state.Folders.Count(folder => !folder.Available);

            var standalonePaths = state.StandaloneFiles;
            var (missingCount, unavailableCount) = standalonePaths.Length > 0
                ? await Task.Run(() => WallpaperRelocation.CountMissing(standalonePaths, token), token)
                : (0, 0);
            if (closing) return;
            if (missingCount == 0 && unavailableCount == 0)
            {
                var changed = added > 0 || removed > 0 || foldersUpdated;
                if (unavailableFolders > 0)
                {
                    ShowImportMessage(changed ? "已刷新壁纸路径" : "已刷新，存在不可用文件夹",
                        $"仍有 {unavailableFolders} 个壁纸文件夹不可用，可在「设置 → 壁纸来源」中查看。",
                        InfoBarSeverity.Warning, autoClose: false);
                }
                else if (changed)
                {
                    var summary = added > 0 && removed > 0 ? $"已自动同步 {added} 个变更路径。" :
                        added > 0 ? $"新识别 {added} 个壁纸。" :
                        foldersUpdated ? "已自动更新改名或移动的文件夹路径。" :
                        "已同步最新壁纸列表。";
                    ShowImportMessage("已刷新壁纸路径", summary, InfoBarSeverity.Success, autoClose: true);
                }
                else
                {
                    ShowImportMessage("已刷新，当前所有壁纸路径均有效", "没有需要修复的路径。", InfoBarSeverity.Informational, autoClose: true);
                }
                return;
            }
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

            ShowImportMessage("正在查找缺失的壁纸…", "", InfoBarSeverity.Informational, autoClose: false);
            var root = folder.Path;
            var plan = await Task.Run(() => WallpaperRelocation.Scan(root, standalonePaths, token), token);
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
            var title = repaired > 0 ? $"已修复 {repaired} 个壁纸路径" :
                reasons.Count > 0 ? "没有可自动修复的路径" : "没有需要修复的路径";
            ShowImportMessage(title, string.Join("，", reasons),
                reasons.Count > 0 ? InfoBarSeverity.Warning : InfoBarSeverity.Success, autoClose: reasons.Count == 0);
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
            if (!closing) RepairPathsButton.IsEnabled = state.StandaloneFiles.Length > 0 || state.Videos.Length > 0 || state.Folders.Length > 0;
        }
    }
}
