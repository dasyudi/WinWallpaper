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
$settingsProcess = Start-Process -FilePath (Join-Path $PSScriptRoot 'build\Release\WinWallpaper.Core.exe') -ArgumentList @('--settings-test', ('"' + $reports + '"')) -PassThru -WindowStyle Hidden
try {
    if (-not $settingsProcess.WaitForExit(15000)) { $settingsProcess.Kill(); $null = $settingsProcess.WaitForExit(5000); throw '单张壁纸设置测试超时。' }
    Get-Content -LiteralPath (Join-Path $reports 'wallpaper-settings-test.txt') -Encoding UTF8
    if ($settingsProcess.ExitCode -ne 0) { throw '单张壁纸设置测试失败。' }
} finally { $settingsProcess.Dispose() }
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
