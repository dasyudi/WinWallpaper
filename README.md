# WinWallpaper 0.1.1-beta.1

WinWallpaper 是 Windows 11 上的本地图片和视频壁纸软件。管理界面使用微软 WinUI 3 / Windows App SDK 2.7.0 官方控件与 Mica；播放核心使用 C++20、Win32、Media Foundation、Direct3D 11 和 DirectComposition。静态图片使用 Windows Imaging Component 解码。支持主显示器。

## 使用

1. 将便携包解压到一个固定位置，双击 `WinWallpaper.exe`。
2. 点击“导入壁纸”，或将本地图片和视频拖入窗口。图片显示在视频上方。首次只导入一个文件时会自动尝试应用，其余情况请选择卡片并点击“设为壁纸”。
3. 右键壁纸卡片，可设置填充、适应或拉伸；视频还可单独设置静音和音量（0%–100%），“当前桌面”卡片也可直接调节当前视频的静音和音量。每张壁纸分别保存适配、静音与音量设置，切换时自动恢复。当音量为 0% 或勾选静音时，核心会剥离音轨并关闭发声模块，避免持续音频解码。
4. 视频可以暂停。图片保持静态显示。点击“取消应用”可恢复 Windows 原壁纸。
5. 点击管理窗口右上角的 × 后，壁纸继续显示；在系统托盘中点击图标可重新打开。右键托盘图标，选择“退出”会关闭管理窗口并停止壁纸。

升级版本前，先从托盘退出旧版核心，再运行新版目录中的 `WinWallpaper.exe`。界面与核心会核对程序版本和通信协议。

## 壁纸与数据保存位置

导入图片和视频时，软件只记录文件的绝对路径，原文件保存在原来的文件夹。

壁纸库列表、当前壁纸和显示偏好保存在 `%LOCALAPPDATA%\DynamicWallpaper\settings.ini`，通常对应 `C:\Users\<用户名>\AppData\Local\DynamicWallpaper\settings.ini`。

“从壁纸库移除”只删除列表记录。原文件移动或重命名后，尝试应用该壁纸，在提示中点击“重新定位”并选择新位置即可更新记录。

整批文件移动后，在壁纸页点击“修复路径”并选择新目录。软件会查找目录及子目录中能唯一匹配完整文件名的条目，修复路径并保留画面适配和静音设置。

## 功能

- 在壁纸页输入文件名的一部分，可同时筛选图片和视频，支持搜索扩展名且不区分大小写。清空输入框可恢复完整列表。
- 应用程序、任务栏、托盘和标题栏统一使用侧脸头像图标。
- 本地导入与拖放，最多保存 100 条壁纸记录。
- 两个分区均按显示项目加载缩略图，同时最多读取两个；右键壁纸卡片可“刷新缩略图”。读取失败后可以重试，关闭管理窗口会取消待处理请求。
- 单张壁纸的画面适配及单张视频的静音、音量（0%–100%）独立保存，在右键菜单或“当前桌面”卡片中直接设置；未播放的壁纸也可提前设置。新导入视频默认填充、静音（音量 100%）、循环播放；音量为 0% 或静音时彻底关闭发声模块。
- “设置 → 窗口覆盖时”可为视频选择继续播放、暂停或停止并释放资源，适用于主屏上的窗口化全屏、无边框全屏、应用全屏、Direct3D 独占全屏，以及铺满桌面工作区的窗口。升级后保留原来的暂停偏好。
- 选择释放资源时，卸载视频引擎、显卡设备和合成资源，保留托盘与窗口检测；重新显示桌面时重新加载并从头播放。手动暂停时暂不重新加载；手动停止后不再自动恢复。
- 锁屏、显示器关闭和系统挂起时暂停视频；恢复时保留手动暂停状态。
- 可选开机启动。勾选后写入当前用户的 Windows 启动项，取消勾选后移除。登录 Windows 后只启动托盘和壁纸。如果桌面尚未就绪，后台会尝试恢复，最多尝试三次。
- 更新到其他目录后，原来的开机启动项会保持开启，设置页会显示“更新为当前版本”按钮。点击“更新为当前版本”后，才会改为从当前程序目录启动；也可关闭开关以移除旧启动项。
- 保存壁纸列表、当前壁纸、每张壁纸的显示方式与每段视频的静音和音量状态，以及全局暂停偏好。旧版全局画面和声音设置会迁移给已有壁纸；重新定位文件会携带该壁纸设置。
- 每次重新打开窗口使用默认 1160×800 尺寸；屏幕可用区域不足时缩小，不保存上次窗口大小。
- 收到任务栏重新创建通知或视频设备丢失事件后，尝试重新连接桌面。
- 管理窗口关闭后退出 WinUI/.NET 界面进程，原生播放核心继续运行；后台无逐帧 UI 刷新或自建视频渲染轮询。

## 文件格式与系统

静态图片支持 JPEG（JPG、JPEG、JFIF）、PNG、BMP、GIF、TIFF、ICO。WebP、HEIC、HEIF 和 AVIF 需要 Windows 提供相应解码器。多帧图片显示首帧，最多支持 6400 万像素。

支持 Windows 11 x64，使用主显示器。优先使用 H.264 编码的 MP4。

可以导入 `.mp4`、`.m4v`、`.mov`、`.mkv`、`.wmv`、`.avi`、`.webm`。能否播放取决于文件内的编码以及 Windows 已安装的媒体解码器。HEVC 等格式可能需要系统提供对应解码器。切换时如果新壁纸加载失败，软件会显示失败原因并尝试恢复原壁纸。

程序优先匹配主显示器对应的 D3D11 硬件设备，并把该设备交给 Media Foundation（优先使用原生 `NV12` 交换链，不支持时自动回退 `BGRA`；静态图片和空闲时按需延迟初始化媒体组件）。具体视频是否使用显卡解码，由硬件、驱动、系统解码器和视频编码共同决定。使用任务管理器的 GPU“Video Decode”引擎可以核对。

播放核心静态链接 MSVC 运行库。管理界面依赖系统已安装的 [微软 .NET 10 x64 运行时](https://dotnet.microsoft.com/download/dotnet/10.0) 和 [Windows App Runtime 2.7 x64](https://learn.microsoft.com/windows/apps/windows-app-sdk/downloads)，当前压缩包不包含这两个系统运行时。运行时不调用 FFmpeg。Windows N 版本需要微软媒体功能包。设置保存在 `%LOCALAPPDATA%\DynamicWallpaper\settings.ini`。

## 构建

工具：微软 Visual Studio Build Tools 2026，MSVC v145（本机 14.50），Windows SDK 10.0.26100 或更新版本，[.NET SDK 10](https://dotnet.microsoft.com/download/dotnet/10.0)，PowerShell。NuGet 依赖还原到项目的 `.packages` 目录。

官方下载：[Visual Studio Build Tools](https://visualstudio.microsoft.com/downloads/)、[Windows SDK](https://developer.microsoft.com/windows/downloads/windows-sdk/)。

```powershell
.\build.ps1
.\package.ps1
```

脚本通过已安装的微软 `vswhere.exe` 定位 MSBuild。程序输出位于 `build\Release\application`，发布压缩包位于 `dist`。需要完整解压应用目录。

便携包只保留实现当前功能需要的运行文件。`ui/PortableRuntime.targets` 是统一文件清单，构建时同步过滤 SDK 运行组件和生成的 `.deps.json`，打包时只复制清单中的文件。新增功能或升级 SDK 后，需要核对依赖并通过后台验证；文件用途及移除项见 [便携包清单](docs/portable-package.md)。

## 测试

```powershell
.\test.ps1
```

默认进行后台检查：构建、微软 MSTest 缩略图和便携依赖测试、列表布局结构检查、独立注册表启动项检查，以及不显示窗口的 WinUI 资源和功能检查。使用已安装的 [FFmpeg](https://ffmpeg.org/download.html) 生成一秒的 320×180 视频，仅用于 Windows 缩略图提取；不播放壁纸，不激活管理窗口、移动鼠标或切换桌面。报告保存在 `artifacts\background`，MSTest 依赖还原到项目的 `.packages`。

需要实机桌面集成验证时，显式运行 `./test.ps1 -Interactive`。该模式额外使用本机安装的 [FFmpeg](https://ffmpeg.org/download.html) 生成 1080p30 H.264/AAC 测试视频，会短暂激活管理窗口、显示全屏探针并切换到桌面，包含 D3D11 实际呈现及 DXGI 独占全屏状态检查，结束后恢复原窗口；使用独立设置目录，不启用开机启动。

原生报告输出到 `artifacts\smoke`，WinUI 控件、通信及主题截图检查输出到 `artifacts\winui-test`。屏幕截图仅保存在本机，不随便携包打包。

## 命令行

```powershell
.\WinWallpaper.Core.exe --tray     # 只启动托盘并尝试恢复壁纸
.\WinWallpaper.Core.exe --pause    # 手动暂停已运行的实例
.\WinWallpaper.Core.exe --resume   # 取消手动暂停，仍服从锁屏等暂停条件
.\WinWallpaper.Core.exe --quit     # 退出已运行的实例
```

## 当前范围

首版不包含多屏配置、网页壁纸、场景编辑器或在线素材库。桌面嵌入涉及 Explorer 的内部窗口结构，Windows 大版本升级后需要重新验证。
