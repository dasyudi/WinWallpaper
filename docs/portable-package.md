# 便携包运行文件

便携包只包含当前功能需要的文件。统一清单位于 `ui/PortableRuntime.targets`，同时约束构建输出、SDK 依赖清单和打包复制。0.1.6 共 16 个文件。

| 文件 | 用途 |
| --- | --- |
| `WinWallpaper.exe` | 管理界面启动程序 |
| `WinWallpaper.dll` | 管理界面及应用逻辑 |
| `WinWallpaper.Core.exe` | 原生播放核心及系统托盘 |
| `WinWallpaper.deps.json` | .NET 运行依赖清单 |
| `WinWallpaper.runtimeconfig.json` | .NET 运行时配置 |
| `WinWallpaper.pri` | 编译后的 XAML 资源 |
| `WinWallpaper.ico` | 窗口和任务栏图标 |
| `WinWallpaper.png` | 标题栏头像 |
| `Microsoft.WinUI.dll` | WinUI 管理界面 |
| `Microsoft.Windows.SDK.NET.dll` | Windows 文件、缩略图、拖放等接口 |
| `WinRT.Runtime.dll` | .NET 与 WinRT 互操作 |
| `Microsoft.InteractiveExperiences.Projection.dll` | WinUI 调度与交互接口 |
| `Microsoft.Windows.ApplicationModel.Resources.Projection.dll` | WinUI 资源接口 |
| `Microsoft.Web.WebView2.Core.Projection.dll` | WinUI 的程序集引用依赖 |
| `Microsoft.WindowsAppRuntime.Bootstrap.Net.dll` | 托管运行时引导 |
| `Microsoft.WindowsAppRuntime.Bootstrap.dll` | 原生运行时引导 |

## 0.1.6 移除的文件

以下 17 个接口库不在应用的托管依赖链中，当前源码未使用对应功能：

```text
Microsoft.Security.Authentication.OAuth.Projection.dll
Microsoft.Windows.ApplicationModel.Background.Projection.dll
Microsoft.Windows.ApplicationModel.DynamicDependency.Projection.dll
Microsoft.Windows.ApplicationModel.WindowsAppRuntime.Projection.dll
Microsoft.Windows.AppLifecycle.Projection.dll
Microsoft.Windows.AppNotifications.Builder.Projection.dll
Microsoft.Windows.AppNotifications.Projection.dll
Microsoft.Windows.BadgeNotifications.Projection.dll
Microsoft.Windows.Foundation.Projection.dll
Microsoft.Windows.Management.Deployment.Projection.dll
Microsoft.Windows.Media.Capture.Projection.dll
Microsoft.Windows.PushNotifications.Projection.dll
Microsoft.Windows.Security.AccessControl.Projection.dll
Microsoft.Windows.Storage.Pickers.Projection.dll
Microsoft.Windows.Storage.Projection.dll
Microsoft.Windows.System.Power.Projection.dll
Microsoft.Windows.System.Projection.dll
```

另移除 `Microsoft.Windows.ApplicationModel.Background.UniversalBGTask.dll` 和 `WebView2Loader.dll`。程序没有使用 SDK 通用后台任务或网页视图。现有文件选择器使用 `Windows.Storage.Pickers`，不使用同名的 `Microsoft.Windows.Storage.Pickers` SDK 组件。

后台验证直接运行发布后的 `WinWallpaper.exe --package-check`，始终不调用窗口激活；验证真实 XAML、深浅主题资源、头像解码、文件选择器初始化、拖放数据和 Windows 视频缩略图。默认测试还检查所有保留的托管程序集都可从应用依赖链到达、所需引用完整，并用缺失 WinUI 的反例验证检查能拒绝缺失依赖。
