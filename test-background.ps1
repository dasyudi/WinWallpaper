param([switch]$SkipBuild)
$ErrorActionPreference = 'Stop'
if (-not $SkipBuild) { & (Join-Path $PSScriptRoot 'build.ps1') }
$dotnet = Join-Path $env:ProgramFiles 'dotnet\dotnet.exe'
if (-not (Test-Path -LiteralPath $dotnet)) { throw '需要已安装的微软 .NET SDK 10：https://dotnet.microsoft.com/download/dotnet/10.0' }
$reports = Join-Path $PSScriptRoot 'artifacts\background'
New-Item -ItemType Directory -Path $reports -Force | Out-Null
[xml]$markup = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'ui\MainWindow.xaml') -Raw -Encoding UTF8
foreach ($name in @('ImagesGrid', 'VideosGrid')) {
    $grid = $markup.SelectSingleNode("//*[local-name()='GridView' and @*[local-name()='Name']='$name']")
    if (-not $grid -or $grid.SelectSingleNode('ancestor::*[local-name()="ScrollViewer"]') -or
        -not $grid.SelectSingleNode('.//*[local-name()="ItemsWrapGrid"]')) {
        throw "$name 必须使用有界的自身滚动和虚拟化面板。"
    }
}
$images = $markup.SelectSingleNode('//*[local-name()="GridView" and @*[local-name()="Name"]="ImagesGrid"]')
if (-not $images.SelectSingleNode('following::*[local-name()="GridView" and @*[local-name()="Name"]="VideosGrid"]')) {
    throw '图片库必须位于视频库上方。'
}
'PASS Both wallpaper sections retain bounded scrolling and virtualization, with images first' |
    Set-Content -LiteralPath (Join-Path $reports 'layout-test.txt') -Encoding utf8
if ($markup.SelectSingleNode('//*[@*[local-name()="Name"]="MuteToggle" or @*[local-name()="Name"]="FitSelector"]')) {
    throw '画面适配和静音只能出现在单张壁纸设置中。'
}
$rootGrid = $markup.SelectSingleNode('//*[local-name()="Grid" and @*[local-name()="Name"]="Root"]')
if (-not $rootGrid -or $rootGrid.GetAttribute('KeyboardAcceleratorPlacementMode') -ne 'Hidden') {
    throw 'Root 必须设置 KeyboardAcceleratorPlacementMode="Hidden"，避免窗口空白处一直弹出 Ctrl+F 提示。'
}
$settingsProcess = Start-Process -FilePath (Join-Path $PSScriptRoot 'build\Release\WinWallpaper.Core.exe') -ArgumentList @('--settings-test', ('"' + $reports + '"')) -PassThru -WindowStyle Hidden
try {
    if (-not $settingsProcess.WaitForExit(15000)) { $settingsProcess.Kill(); $null = $settingsProcess.WaitForExit(5000); throw '单张壁纸设置测试超时。' }
    Get-Content -LiteralPath (Join-Path $reports 'wallpaper-settings-test.txt') -Encoding UTF8
    if ($settingsProcess.ExitCode -ne 0) { throw '单张壁纸设置测试失败。' }
} finally { $settingsProcess.Dispose() }
if (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) { throw '需要已安装的 FFmpeg 7 或更新版本：https://ffmpeg.org/download.html' }
$audioVideo = Join-Path $reports 'audio-test-input.mp4'
& ffmpeg -hide_banner -loglevel error -f lavfi -i 'color=c=navy:s=320x180:r=15' -f lavfi -i 'sine=frequency=440:sample_rate=48000' -t 2 -c:v libx264 -preset ultrafast -pix_fmt yuv420p -c:a aac -movflags +faststart -y $audioVideo
if ($LASTEXITCODE -ne 0) { throw '生成后台音频测试视频失败。' }
$audioReport = Join-Path $reports 'audio-test.txt'
if (Test-Path -LiteralPath $audioReport) { Remove-Item -LiteralPath $audioReport -Force }
$audioProcess = Start-Process -FilePath (Join-Path $PSScriptRoot 'build\Release\WinWallpaper.Core.exe') -ArgumentList @('--audio-test', ('"' + $audioVideo + '"'), ('"' + $reports + '"')) -PassThru -WindowStyle Hidden
try {
    if (-not $audioProcess.WaitForExit(30000)) { $audioProcess.Kill(); $null = $audioProcess.WaitForExit(5000); throw '后台音频模块关闭测试超时。' }
    if (Test-Path -LiteralPath $audioReport) { Get-Content -LiteralPath $audioReport -Encoding UTF8 }
    if ($audioProcess.ExitCode -ne 0) { throw '后台音频模块关闭测试失败。' }
} finally { $audioProcess.Dispose() }
$switchReport = Join-Path $reports 'paused-switch-test.txt'
if (Test-Path -LiteralPath $switchReport) { Remove-Item -LiteralPath $switchReport -Force }
$switchProcess = Start-Process -FilePath (Join-Path $PSScriptRoot 'build\Release\WinWallpaper.Core.exe') -ArgumentList @('--paused-switch-test', ('"' + $audioVideo + '"'), ('"' + $reports + '"')) -PassThru -WindowStyle Hidden
try {
    if (-not $switchProcess.WaitForExit(30000)) { $switchProcess.Kill(); $null = $switchProcess.WaitForExit(5000); throw '后台切换测试超时。' }
    if (Test-Path -LiteralPath $switchReport) { Get-Content -LiteralPath $switchReport -Encoding UTF8 }
    if ($switchProcess.ExitCode -ne 0) { throw '后台切换测试失败。' }
} finally { $switchProcess.Dispose() }
& $dotnet test (Join-Path $PSScriptRoot 'tests\Wallpaper.Tests\Wallpaper.Tests.csproj') -c Release --results-directory $reports --logger 'trx;LogFileName=background-tests.trx' --verbosity minimal
if ($LASTEXITCODE -ne 0) { throw '后台逻辑或便携依赖检查失败。' }
$core = Join-Path $PSScriptRoot 'build\Release\WinWallpaper.Core.exe'
$startupReport = Join-Path $reports 'startup-test.txt'
if (Test-Path -LiteralPath $startupReport) { Remove-Item -LiteralPath $startupReport -Force }
$process = Start-Process -FilePath $core -ArgumentList @('--startup-test', ('"' + $reports + '"')) -PassThru -WindowStyle Hidden
try {
    if (-not $process.WaitForExit(15000)) { $process.Kill(); $null = $process.WaitForExit(5000); throw '开机启动后台测试超时。' }
    Get-Content -LiteralPath (Join-Path $reports 'startup-test.txt') -Encoding UTF8
    if ($process.ExitCode -ne 0) { throw '开机启动后台测试失败。' }
} finally { $process.Dispose() }
& (Join-Path $PSScriptRoot 'test-package.ps1')
