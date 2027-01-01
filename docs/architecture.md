# 架构

## 运行结构

`WinWallpaper.exe` 是 WinUI 3 / Windows App SDK 2.7.0 的 C#/.NET 10 管理界面。`WinWallpaper.Core.exe` 是 C++ 原生播放核心，包含隐藏控制窗口和嵌入 Explorer 的壁纸子窗口。关闭管理界面后前端进程退出，核心继续处理托盘、媒体回调、电源通知和每秒一次的前台状态检测。

前端通过同一用户会话中的 WM_COPYDATA 发送有界 UTF-16 命令。`Protocol.cpp` 负责报文及参数校验，`AppIpc.cpp` 负责分派与状态快照，`App.cpp` 负责播放生命周期、桌面通知和托盘。所有命令在执行前检查内嵌 NUL、终止字符、长度、参数数量和枚举范围。导入最多接受 100 个路径，不对超量报文执行文件操作。

请求状态时核心写入 UTF-8 JSON 快照，前端在串行后台任务中同步请求后读取。发送操作前先核对应用版本与协议；读取快照时核对控制窗口 PID、文件大小、字段和视频路径。命令失败通过返回值和独立的命令错误传回界面，导入结果和切换失败涉及的文件通过快照传回。快照未变化时不重写文件；前端关闭后不再轮询。该通信供本地同一用户会话使用，没有建立网络服务。

视频库的 GridView 在有界网格中使用自身滚动及 ItemsWrapGrid 虚拟化。ContainerContentChanging 的后续阶段为实际生成的项目请求缩略图，不遍历整个列表；导航回视频库时只补充可见项。共享队列最多执行两个读取，取得队列位置后再次检查容器是否仍绑定该项目，跳过已回收或已移除的项目。每个视频项目合并并发请求并保留成功结果，当前预览复用相同加载；失败后冷却十秒才接受普通重试，右键刷新可立即重新读取。缩略图请求与解码宽度为 480 像素。窗口关闭时取消 WinRT 读取和排队任务，并停止状态刷新，界面版本直接来自程序集。

播放器在首次打开视频时按需调用 `MFStartup(MF_VERSION, MFSTARTUP_LITE)`（失败回退 `MFSTARTUP_FULL`），避免空闲时常驻媒体组件。创建时优先选择主显示器所在的 D3D11 硬件设备并启用多线程保护，通过 `IMFDXGIDeviceManager` 交给 `IMFMediaEngine`。输出格式优先使用原生 `DXGI_FORMAT_NV12`（不支持时自动回退 `DXGI_FORMAT_B8G8R8A8_UNORM`），读取元数据后启用 windowless swap-chain 模式，并等首帧解码（及恢复进度时的 Seek）就绪后再将交换链表面绑定到 DirectComposition visual 提交呈现，避免空交换链黑闪。暂停时调用 `IDXGIDevice3::Trim()` 主动回收驱动临时显存，重复尺寸/适配的 `UpdateVideoStream` 直接短路。应用不执行 CPU 逐帧拷贝，也不运行每秒 60 次的自建渲染循环。

当视频静音或音量为 `0%` 时，核心通过自定义 `IMFMediaEngineExtension` / `VideoOnlyMediaSource` 在 `IMFPresentationDescriptor` 阶段直接剥离音轨，并结合 `MF_MEDIA_ENGINE_FORCEMUTE` 创建引擎，避免实例化音频解码器、Streaming Audio Renderer 和活跃的 WASAPI 渲染流（Windows 11 `mfmediaengine.dll` 本身会在 `CreateInstance` 期间注册一个进程级 `AudioSessionStateInactive` 监听项，但 `AudioSessionStateActive` 始终为 `0`）。运行中在“有声”与“静音/零音量”之间切换时，复用 D3D11/DirectComposition 在当前时间戳无缝重建引擎并保留旧画面至首帧就绪；非零音量调整则原地调用 `SetVolume`。

Media Foundation 异步回调仅向控制窗口投递消息，不在回调线程中访问窗口或直接重入播放器。每次替换视频都会变更代次编号，过期媒体回调和窗口销毁通知被丢弃；播放器关闭时先断开回调目标，再依次释放媒体引擎、交换链、合成资源和设备。暂停状态仅在媒体操作成功后更新，失败时保留之前状态以便重试。

切换壁纸时，核心将原壁纸暂停在最后一帧，并在原窗口后方加载新壁纸。确认新视频已出帧且可以播放或停在暂停帧后，才保存新选择并释放原窗口。加载失败或取消切换时复用原窗口；若原窗口已丢失，再尝试重新打开原壁纸。覆盖触发资源释放时同时关闭两套播放资源，待应用的视频在返回桌面时再加载。

## 桌面嵌入

查找 Explorer 的 `SHELLDLL_DefView` 和 `WorkerW`；新版 Windows 11 的无重定向 Progman 使用其子窗口背景层。壁纸窗口设为 `WS_CHILD`、不激活并返回透明命中测试，保留桌面图标交互。DirectComposition 承载窗口使用 `WS_EX_NOREDIRECTIONBITMAP`，明确排在图标层之后、静态背景 WorkerW 之前。已经存在背景层时只查询，不重复发送桌面创建消息，以免 Explorer 重新排列窗口。

Explorer 的背景层接口没有稳定的公开壁纸承载 API。实现局限于 Windows 11，需要对新系统版本复测。收到 `TaskbarCreated` 或壁纸窗口销毁通知后进行有限次数的重连；测试模拟了通知，没有重启用户的 Explorer 进程。

## 暂停策略

手动暂停、会话锁定、会话显示器关闭、系统挂起、省电模式、使用电池、主屏全屏覆盖和最大化窗口覆盖分别维护状态。任一条件生效即暂停；某一条件解除不清除其他条件。当前会话的显示状态使用 `GUID_SESSION_DISPLAY_STATUS`，避免与控制台显示状态混用；电源与省电状态结合 `GetSystemPowerStatus`、`GUID_ACDC_POWER_SOURCE`、`GUID_POWER_SAVING_STATUS` 与 `PBT_APMPOWERSTATUSCHANGE` 实时同步（休眠唤醒时同步刷新）。

定时轮播采用独立的可合并定时器 `SlideshowTimer`，仅在开启定时轮播且存在当前壁纸时按剩余间隔单次定时。顺序模式按解析库顺序（置顶优先，其次遵循持久化手动排序 `[CustomOrder]`）循环，随机模式通过洗牌袋遍历所有候选壁纸且避免连续重复；锁屏、息屏、休眠、手动暂停、窗口覆盖或电池/省电暂停时延后至条件解除后再切换。目录扫描、重定位与路径修复统一按 `IsReparseTagNameSurrogate` 仅跳过符号链接与挂载点，放行 OneDrive 等云同步重解析目录。

窗口覆盖检测优先 O(1) 复检上一次覆盖窗口，其次检查前台窗口（单次查询候选状态与 DWM），最后才枚举可见顶层窗口并跳过已检查窗口。活跃视频需要覆盖检测时，同时注册低频合并 `SetWinEventHook`（`FOREGROUND`、`MINIMIZE`、`MOVESIZEEND`）与可合并保底定时器；命中覆盖窗口期间，再为该目标窗口按需挂载定向事件钩子（`DESTROY`、`HIDE`、`LOCATIONCHANGE`、`CLOAKED`），以便关闭、隐藏、点击还原、拖拽缩小最大化窗口或切虚拟桌面时立即感知并恢复，解除覆盖后随即卸载定向钩子；空闲、锁屏、息屏、挂起和未开启覆盖释放的手动/电池暂停期间停用钩子与定时器。DWM 可见边界覆盖主屏完整边界时按全屏处理；边界覆盖主屏工作区时按工作区覆盖处理，不要求窗口具有最大化标记，因此覆盖有边框的窗口化全屏、无边框全屏和无边框工作区窗口。排除本进程、桌面、任务栏、最小化、隐藏、cloaked、透明点击穿透以及已知非不透明的分层窗口。覆盖窗口失去焦点时仍会检测到，不会因切换到小窗口而恢复。

几何判断未命中时，对位于主屏且符合上述过滤条件的前台窗口查询 `SHQueryUserNotificationState`。仅 `QUNS_RUNNING_D3D_FULL_SCREEN` 作为 Direct3D 独占全屏补充，处理 DWM 仍报告旧窗口边界的情况；不把 `QUNS_BUSY`、演示模式或免打扰状态当成覆盖。Windows 全屏优化将游戏转为无边框运行时，仍由几何覆盖判断处理。应用不注入或挂钩游戏进程。

全屏与最大化覆盖共用现有 `PauseFullscreen` 偏好，并新增 `ReleaseOnCover` 偏好。界面“窗口覆盖时”以继续播放、暂停、停止并释放资源三个选择组合这两个设置；旧版没有 `ReleaseOnCover` 时默认沿用暂停。每秒检查一次，不逐帧检测；不合并多个普通小窗口的覆盖区域，也不因只遮住部分桌面而暂停。

自动释放通过独立的 `autoUnloaded_` 状态与手动停止区分。保留当前视频路径，关闭媒体引擎并释放 D3D11、DXGI 管理器、交换链、DirectComposition 和壁纸窗口，核心控制进程继续运行。状态快照用 `ResourcesReleased` 标识资源已卸载，`Running` 在自动释放期间仍为真，以便管理界面与托盘继续接受暂停、恢复和停止操作。

覆盖解除且手动暂停、锁屏、关屏、挂起均已解除时，重新创建播放器并通过 `IMFMediaEngineEx::SetCurrentTimeEx(..., MF_MEDIA_ENGINE_SEEK_MODE_APPROXIMATE)`（MP4/MOV/M4V 额外读取 `stts`/`stss` 对齐至最近关键帧）快速恢复到卸载前进度附近继续播放，避免高分长 GOP 视频跨关键帧突发解码卡顿。手动停止或切换新壁纸会清空恢复进度和自动释放状态。覆盖期间应用视频会直接进入释放状态，避免短暂分配设备；任务栏重建不会重新加载已释放的播放器。媒体回调仍通过代次编号排除过期消息。

当主设置开启“其他应用播放音频时自动静音”且当前有声视频处于实际播放状态时，核心按需通过原生 WASAPI `IAudioSessionManager2` 枚举活跃音频渲染会话（跳过本进程、系统提示音和已静音会话），检测到其他进程正在发声时对播放器执行原地 `SetMuted(true)`，不剥离音轨也不重建引擎，其他音频结束后立即恢复。

## 数据与启动

每张壁纸的画面适配、静音、音量（0–100）、播放倍速（50–200，对应 0.5×–2.0×）、置顶与收藏状态由路径关联的 `WallpaperPreferences` 保存，INI 的 `WallpaperN` 节与同次保存的 `Library` 索引对应，手动排序保存于 `[CustomOrder]` 节，整体原子重写。旧文件缺少单张设置时读取旧版 `General/Fit`、`General/Mute`、`General/Volume` 作为迁移值（音量默认 100，倍速默认 100，置顶/收藏默认关闭），新导入视频显式使用填充、静音、音量 100、倍速 100、未置顶、未收藏默认值。删除会清理关联项和自定义排序，重新定位与 NTFS File ID 自动追踪会迁移设置和排序位置，目标已在库中时保留目标设置。

右键菜单使用官方 WinUI `RadioMenuFlyoutItem` 和 `ToggleMenuFlyoutItem`，按该卡片创建置顶/收藏勾选项、适配单选组、静音勾选项、音量预设/自定义滑块子菜单与播放倍速单选子菜单；“当前桌面”卡片同时提供当前视频的静音与音量控制。命令 `video-fit`、`video-mute`、`video-volume`、`video-audio`、`video-speed`、`video-pin`、`video-favorite`、`reorder`、`battery-policy`、`slideshow`、`next-wallpaper`、`theme`（协议 v8）分别携带目标路径、排序列表或全局策略参数，核心校验库内路径、取值和参数数量后先持久化再更新播放器或重建库顺序。只有目标等于当前播放路径时才更新播放器，仅在对应项变化时调用底层接口，静音/零音量与有声之间切换会触发无缝引擎重建；非零音量与播放倍速原地生效；启动、切换、自动重载均按播放路径取设置。状态快照中的 `VideoSettings` 与 `Videos` 数组保持相同顺序，不重复长路径，并携带 `StandaloneFileStates`、`Excluded`、`Theme` 和 `LibraryTruncated`，客户端校验数量和范围；窗口前台自动重扫通过 `rescan-async` 在核心后台线程执行后回主线程合并提交；核心维护 `statusDirty_` 标记，状态未变且启动项缓存有效时对修订号感知请求直接零分配返回。主设置只提供全局窗口覆盖、电池/省电策略、定时轮播、其他应用发声自动静音、应用主题、启动项和壁纸来源操作。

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
