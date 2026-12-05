param(
    [ValidateSet('Release', 'Debug')][string]$Configuration = 'Release'
)
$ErrorActionPreference = 'Stop'
$vsLocator = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vsLocator)) {
    throw '需要微软 Visual Studio Build Tools 2026（C++ 桌面开发）和 Windows SDK 10.0.26100 或更新版本：https://visualstudio.microsoft.com/downloads/'
}
$installation = & $vsLocator -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $installation) { throw '未找到已安装的 MSVC x64 编译器，请通过 Visual Studio Installer 安装 C++ 桌面开发组件。' }
$msbuild = Join-Path $installation 'MSBuild\Current\Bin\amd64\MSBuild.exe'
& $msbuild (Join-Path $PSScriptRoot 'Wallpaper.Core.vcxproj') /m /nologo /v:minimal "/p:Configuration=$Configuration" /p:Platform=x64
if ($LASTEXITCODE -ne 0) { throw "MSBuild 编译失败，退出码：$LASTEXITCODE" }
$uiProject = Join-Path $PSScriptRoot 'ui\Wallpaper.UI.csproj'
$dotnet = Join-Path $env:ProgramFiles 'dotnet\dotnet.exe'
if (-not (Test-Path -LiteralPath $dotnet)) { throw '需要已安装的微软 .NET SDK 10：https://dotnet.microsoft.com/download/dotnet/10.0' }
& $dotnet restore $uiProject --configfile (Join-Path $PSScriptRoot 'NuGet.Config') --verbosity minimal
if ($LASTEXITCODE -ne 0) { throw 'WinUI 项目依赖还原失败。' }
$application = Join-Path $PSScriptRoot "build\$Configuration\application"
& $dotnet publish $uiProject --no-restore -c $Configuration -p:Platform=x64 --self-contained false -o $application --verbosity minimal
if ($LASTEXITCODE -ne 0) { throw 'WinUI 3 编译失败。' }
Copy-Item -LiteralPath (Join-Path $PSScriptRoot "build\$Configuration\WinWallpaper.Core.exe") -Destination $application -Force
Write-Output (Join-Path $application 'WinWallpaper.exe')
