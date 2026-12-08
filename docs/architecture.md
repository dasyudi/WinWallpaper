# 架构

## 运行结构

`WinWallpaper.exe` 是 WinUI 3 / Windows App SDK 2.7.0 的 C#/.NET 10 管理界面。`WinWallpaper.Core.exe` 是 C++ 原生播放核心，包含隐藏控制窗口和嵌入 Explorer 的壁纸子窗口。关闭管理界面后前端进程退出，核心继续处理托盘、媒体回调、电源通知和每秒一次的前台状态检测。

前端通过同一用户会话中的 WM_COPYDATA 发送有界 UTF-16 命令。`Protocol.cpp` 负责报文及参数校验，`AppIpc.cpp` 负责分派与状态快照，`App.cpp` 负责播放生命周期、桌面通知和托盘。所有命令在执行前检查内嵌 NUL、终止字符、长度、参数数量和枚举范围。导入最多接受 100 个路径，不对超量报文执行文件操作。

请求状态时核心写入 UTF-8 JSON 快照，前端在串行后台任务中同步请求后读取。发送操作前先核对应用版本与协议；读取快照时核对控制窗口 PID、文件大小、字段和视频路径。命令失败通过返回值和独立的命令错误传回界面，导入结果和切换失败涉及的文件通过快照传回。快照未变化时不重写文件；前端关闭后不再轮询。该通信供本地同一用户会话使用，没有建立网络服务。

视频库的 GridView 在有界网格中使用自身滚动及 ItemsWrapGrid 虚拟化。ContainerContentChanging 的后续阶段为实际生成的项目请求缩略图，不遍历整个列表；导航回视频库时只补充可见项。共享队列最多执行两个读取，取得队列位置后再次检查容器是否仍绑定该项目，跳过已回收或已移除的项目。每个视频项目合并并发请求并保留成功结果，当前预览复用相同加载；失败后冷却十秒才接受普通重试，右键刷新可立即重新读取。缩略图请求与解码宽度为 480 像素。窗口关闭时取消 WinRT 读取和排队任务，并停止状态刷新，界面版本直接来自程序集。

播放器创建 D3D11 硬件设备并启用多线程保护，通过 `IMFDXGIDeviceManager` 交给 `IMFMediaEngine`。读取元数据后启用 windowless swap-chain 模式，把交换链交给 DirectComposition visual，由系统呈现帧。应用不执行 CPU 逐帧拷贝，也不运行每秒 60 次的自建渲染循环。

Media Foundation 异步回调仅向控制窗口投递消息，不在回调线程中访问窗口或直接重入播放器。每次替换视频都会变更代次编号，过期媒体回调和窗口销毁通知被丢弃；播放器关闭时先断开回调目标，再依次释放媒体引擎、交换链、合成资源和设备。暂停状态仅在媒体操作成功后更新，失败时保留之前状态以便重试。

切换壁纸时，设置继续记录上次确认可播放的视频。新视频开始播放后，核心才保存新选择。如果加载时处于暂停状态，核心会请求播放器显示新视频的第一帧，完成后保存新选择。加载失败或超时时，核心尝试重新打开原壁纸，保留新视频的错误供用户处理。覆盖触发资源释放期间，待应用的视频在返回桌面时再加载。

## 桌面嵌入

查找 Explorer 的 `SHELLDLL_DefView` 和 `WorkerW`；新版 Windows 11 的无重定向 Progman 使用其子窗口背景层。壁纸窗口设为 `WS_CHILD`、不激活并返回透明命中测试，保留桌面图标交互。DirectComposition 承载窗口使用 `WS_EX_NOREDIRECTIONBITMAP`，明确排在图标层之后、静态背景 WorkerW 之前。已经存在背景层时只查询，不重复发送桌面创建消息，以免 Explorer 重新排列窗口。

Explorer 的背景层接口没有稳定的公开壁纸承载 API。实现局限于 Windows 11，需要对新系统版本复测。收到 `TaskbarCreated` 或壁纸窗口销毁通知后进行有限次数的重连；测试模拟了通知，没有重启用户的 Explorer 进程。

## 暂停策略

手动暂停、会话锁定、会话显示器关闭、系统挂起、主屏全屏覆盖和最大化窗口覆盖分别维护状态。任一条件生效即暂停；某一条件解除不清除其他条件。当前会话的显示状态使用 `GUID_SESSION_DISPLAY_STATUS`，避免与控制台显示状态混用。

窗口覆盖检测先检查前台窗口，再枚举可见顶层窗口，找出覆盖主屏的窗口。DWM 可见边界覆盖主屏完整边界时按全屏处理；边界覆盖主屏工作区时按工作区覆盖处理，不要求窗口具有最大化标记，因此覆盖有边框的窗口化全屏、无边框全屏和无边框工作区窗口。排除本进程、桌面、任务栏、最小化、隐藏、cloaked、透明点击穿透以及已知非不透明的分层窗口。覆盖窗口失去焦点时仍会检测到，不会因切换到小窗口而恢复。

几何判断未命中时，对位于主屏且符合上述过滤条件的前台窗口查询 `SHQueryUserNotificationState`。仅 `QUNS_RUNNING_D3D_FULL_SCREEN` 作为 Direct3D 独占全屏补充，处理 DWM 仍报告旧窗口边界的情况；不把 `QUNS_BUSY`、演示模式或免打扰状态当成覆盖。Windows 全屏优化将游戏转为无边框运行时，仍由几何覆盖判断处理。应用不注入或挂钩游戏进程。

全屏与最大化覆盖共用现有 `PauseFullscreen` 偏好，并新增 `ReleaseOnCover` 偏好。界面“窗口覆盖时”以继续播放、暂停、停止并释放资源三个选择组合这两个设置；旧版没有 `ReleaseOnCover` 时默认沿用暂停。每秒检查一次，不逐帧检测；不合并多个普通小窗口的覆盖区域，也不因只遮住部分桌面而暂停。

自动释放通过独立的 `autoUnloaded_` 状态与手动停止区分。保留当前视频路径，关闭媒体引擎并释放 D3D11、DXGI 管理器、交换链、DirectComposition 和壁纸窗口，核心控制进程继续运行。状态快照用 `ResourcesReleased` 标识资源已卸载，`Running` 在自动释放期间仍为真，以便管理界面与托盘继续接受暂停、恢复和停止操作。

覆盖解除且手动暂停、锁屏、关屏、挂起均已解除时，重新创建播放器并从头播放。手动停止会清空路径和自动释放状态。覆盖期间应用视频会直接进入释放状态，避免短暂分配设备；任务栏重建不会重新加载已释放的播放器。媒体回调仍通过代次编号排除过期消息。

## 数据与启动

每张壁纸的画面适配和静音由路径关联的 `WallpaperPreferences` 保存，INI 的 `WallpaperN` 节与同次保存的 `Library` 索引对应，整体原子重写。旧文件缺少单张设置时读取旧版 `General/Fit`、`General/Mute` 作为迁移值，新导入视频显式使用填充、静音默认值。删除会清理关联项，重新定位会迁移设置，目标已在库中时保留目标设置。

右键菜单使用官方 WinUI `RadioMenuFlyoutItem` 和 `ToggleMenuFlyoutItem`，按该卡片创建适配单选组和静音勾选项。命令 `video-fit`、`video-mute` 分别携带目标路径和单项值，核心校验库内路径、取值和参数数量后保存。只有目标等于当前播放路径时才更新播放器，保存失败则回退；启动、切换、自动重载均按播放路径取设置。状态快照中的 `VideoSettings` 与 `Videos` 数组保持相同顺序，不重复长路径，客户端校验数量和范围。主设置只提供全局窗口覆盖及启动项操作。

视频只保存绝对路径，不复制或上传。加载时规范化路径并按 Windows 大小写规则去重；忽略不合法的条目并保留其余列表。INI 在内存中生成完整 UTF-16 内容，经 `FileStore.h` 一次写入暂存文件、检查字节数并刷新后替换目标文件。JSON 快照复用相同写入实现；保留跨设备替换标志以兼容当前系统的数据目录行为。开机启动项仅在用户切换开关或点击更新按钮时修改，采用 `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`，启动原生核心的 --tray 模式。核心静态链接 CRT；WinUI 管理界面采用共享运行时，发布包需完整解压，打包脚本校验两个可执行文件与发布版本一致。

启动项读取区分未设置、当前程序和需要更新三种状态；存在但指向其他目录、参数错误或类型异常的应用启动项都保留为需要更新。命令用 Windows 的 `CommandLineToArgvW` 解析，路径按大小写不敏感规则与规范化后的当前核心路径比较。快照中的 `Startup` 表示应用启动项存在，`StartupNeedsUpdate` 表示需要用户修复；界面保持开关开启并显示“更新为当前版本”，点击后使用现有启动命令写入当前路径。读取不会修改注册表，关闭开关会移除旧项。原生测试仅在独立的 `HKCU\Software\DynamicWallpaper.Tests` 子项下验证注册表读写；测试会话快照使用关闭状态，继续拒绝修改真实启动项。

## 参考资料

- [Media Engine windowless swap-chain 模式](https://learn.microsoft.com/windows/win32/api/mfmediaengine/nf-mfmediaengine-imfmediaengineex-enablewindowlessswapchainmode)
- [DXGI 设备管理器与视频加速](https://learn.microsoft.com/windows/win32/medfound/mf-media-engine-dxgi-manager)
- [微软 Media Foundation / DirectComposition 示例](https://github.com/microsoft/media-foundation/tree/master/samples/MediaEngineDCompWin32Sample)
- [Windows 电源状态 GUID](https://learn.microsoft.com/windows/win32/power/power-setting-guids)
- [Windows Direct3D 独占全屏通知状态](https://learn.microsoft.com/windows/win32/api/shellapi/ne-shellapi-query_user_notification_state)
- [DXGI 全屏状态查询](https://learn.microsoft.com/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-getfullscreenstate)
- [微软全屏优化说明](https://devblogs.microsoft.com/directx/demystifying-full-screen-optimizations/)

项目使用 Windows SDK 自带的 WRL/COM 接口，未引入第三方播放库。
