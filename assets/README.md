# 应用头像

`avatar-source.png` 保存用户选定的原图，对应 `exec-3d11173a-e238-441e-b760-8d50dc86d5f3.png`。

`WinWallpaper.png` 为方形头像：从原图的 `(192, 40)` 开始截取 `768×768` 区域，使用已安装的 FFmpeg Lanczos 缩放到 `512×512`，保留原画内容。

`WinWallpaper.ico` 使用同一方形头像，包含 16、24、32、48、64、128、256 像素的 RGBA PNG 图层，由 FFmpeg 的 ICO 封装器生成。UI 可执行文件和原生核心嵌入此图标，WinUI 窗口在启动时使用同一 ICO 文件，标题栏使用 PNG。

原图只随源码保存；便携包只包含生成的 ICO、PNG 和程序文件。

窗口图标使用微软的 [AppWindow.SetIcon](https://learn.microsoft.com/windows/windows-app-sdk/api/winrt/microsoft.ui.windowing.appwindow.seticon) 接口，路径指向程序目录中的 `WinWallpaper.ico`。
