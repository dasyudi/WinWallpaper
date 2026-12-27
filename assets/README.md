# 应用图标

`avatar-source.png` 保存用户选定的 `1024×1024` 原图。

`WinWallpaper.png` 为透明背景的 `512×512` RGBA PNG 图标：从原图去除外部白色背景并居中裁切后，使用已安装的 FFmpeg Lanczos 缩放到 `512×512`。

`WinWallpaper.ico` 使用同一透明背景源图，包含 16、24、32、48、64、128、256 像素的 32 位 RGBA PNG 图层（各尺寸均以 FFmpeg Lanczos 生成）。UI 可执行文件和原生核心嵌入此图标，WinUI 窗口在启动时使用同一 ICO 文件，标题栏使用 PNG。

原图只随源码保存；便携包只包含生成的 ICO、PNG 和程序文件。

窗口图标使用微软的 [AppWindow.SetIcon](https://learn.microsoft.com/windows/windows-app-sdk/api/winrt/microsoft.ui.windowing.appwindow.seticon) 接口，路径指向程序目录中的 `WinWallpaper.ico`。
