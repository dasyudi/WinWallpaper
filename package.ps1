param([string]$Version = '', [switch]$SkipBuild)
$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($Version)) {
    [xml]$uiProject = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'ui\Wallpaper.UI.csproj') -Raw -Encoding UTF8
    $Version = $uiProject.SelectSingleNode('//Version').InnerText.Trim()
}
if ($Version -notmatch '^\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?$') { throw '版本格式应为 x.y.z 或 x.y.z-prerelease。' }
if (-not $SkipBuild) { & (Join-Path $PSScriptRoot 'build.ps1') -Configuration Release }
$application = Join-Path $PSScriptRoot 'build\Release\application'
foreach ($executable in @('WinWallpaper.exe', 'WinWallpaper.Core.exe')) {
    $actual = (Get-Item -LiteralPath (Join-Path $application $executable)).VersionInfo.ProductVersion.Split('+')[0]
    if ($actual -ne $Version) { throw "$executable 的版本为 $actual，与发布版本 $Version 不一致。" }
}
$packageName = "WinWallpaper-v$Version-windows-x64-portable"
$output = Join-Path $PSScriptRoot "dist\$packageName"
$manifest = Get-Content -LiteralPath (Join-Path $application 'WinWallpaper.deps.json') -Raw -Encoding UTF8 | ConvertFrom-Json
$target = $manifest.targets.PSObject.Properties[$manifest.runtimeTarget.name].Value
if (-not $target) { throw '无法读取应用运行依赖清单。' }
$files = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
[xml]$portable = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'ui\PortableRuntime.targets') -Raw -Encoding UTF8
foreach ($item in $portable.SelectNodes('//PortableRuntimeFile')) {
    foreach ($name in $item.Include.Split(';')) { $null = $files.Add($name) }
}
if ($files.Count -eq 0) { throw '便携文件清单为空。' }
foreach ($library in $target.PSObject.Properties.Value) {
    foreach ($kind in @('runtime', 'native')) {
        foreach ($asset in $library.$kind.PSObject.Properties) {
            $name = [IO.Path]::GetFileName($asset.Name)
            if (-not $files.Contains($name)) { throw "运行依赖尚未审核：$name" }
        }
    }
    foreach ($asset in $library.runtimeTargets.PSObject.Properties) {
        if ($asset.Value.rid -eq 'win-x64' -and -not $files.Contains([IO.Path]::GetFileName($asset.Name))) { throw "运行依赖尚未审核：$($asset.Name)" }
    }
}
foreach ($name in $files) {
    if (-not (Test-Path -LiteralPath (Join-Path $application $name) -PathType Leaf)) { throw "缺少运行文件：$name" }
}
New-Item -ItemType Directory -Path $output -Force | Out-Null
$resolvedOutput = (Resolve-Path -LiteralPath $output).Path
$distRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot 'dist')).Path
if ($resolvedOutput -ne (Join-Path $distRoot $packageName) -or
    ((Get-Item -LiteralPath $output -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw '发布目录路径检查失败。' }
if (Get-ChildItem -LiteralPath $output -Directory -Force) { throw '发布目录包含非预期子目录，请使用空的发布目录。' }
# Copy only declared runtime assets; discard leftovers from older packages.
foreach ($name in $files) { Copy-Item -LiteralPath (Join-Path $application $name) -Destination $output -Force }
Get-ChildItem -LiteralPath $output -File -Force | Where-Object { -not $files.Contains($_.Name) } |
    ForEach-Object { Remove-Item -LiteralPath $_.FullName -Force }
$archive = "$output.zip"
Compress-Archive -LiteralPath $output -DestinationPath $archive -Force
$hash = Get-FileHash -LiteralPath $archive -Algorithm SHA256
($hash.Hash.ToLowerInvariant() + '  ' + [IO.Path]::GetFileName($archive)) | Set-Content -LiteralPath "$archive.sha256" -Encoding ascii
$hash
