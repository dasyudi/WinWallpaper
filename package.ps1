param([string]$Version = '0.1.0', [switch]$SkipBuild)
$ErrorActionPreference = 'Stop'
if ($Version -notmatch '^\d+\.\d+\.\d+$') { throw '版本格式应为 x.y.z。' }
if (-not $SkipBuild) { & (Join-Path $PSScriptRoot 'build.ps1') -Configuration Release }
$application = Join-Path $PSScriptRoot 'build\Release\application'
foreach ($executable in @('WinWallpaper.exe', 'WinWallpaper.Core.exe')) {
    $actual = (Get-Item -LiteralPath (Join-Path $application $executable)).VersionInfo.ProductVersion.Split('+')[0]
    if ($actual -ne $Version) { throw "$executable 的版本为 $actual，与发布版本 $Version 不一致。" }
}
$output = Join-Path $PSScriptRoot "dist\WinWallpaper-$Version-win-x64"
New-Item -ItemType Directory -Path $output -Force | Out-Null
Get-ChildItem -LiteralPath $application -File | Where-Object Extension -ne '.pdb' | Copy-Item -Destination $output -Force
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'README.md') -Destination $output -Force
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'TESTING.md') -Destination $output -Force
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'CHANGELOG.md') -Destination $output -Force
$archive = "$output.zip"
Compress-Archive -LiteralPath $output -DestinationPath $archive -Force
$hash = Get-FileHash -LiteralPath $archive -Algorithm SHA256
($hash.Hash.ToLowerInvariant() + '  ' + [IO.Path]::GetFileName($archive)) | Set-Content -LiteralPath "$archive.sha256" -Encoding ascii
$hash
