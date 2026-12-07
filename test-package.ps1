param([string]$ApplicationDirectory = (Join-Path $PSScriptRoot 'build\Release\application'))
$ErrorActionPreference = 'Stop'
$reports = Join-Path $PSScriptRoot 'artifacts\background'
New-Item -ItemType Directory -Path $reports -Force | Out-Null
$video = Join-Path $reports 'package-input.mp4'
if (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) { throw '需要已安装的 FFmpeg 7 或更新版本：https://ffmpeg.org/download.html' }
& ffmpeg -hide_banner -loglevel error -f lavfi -i 'color=c=teal:s=320x180:r=12' -t 1 -c:v libx264 -preset ultrafast -pix_fmt yuv420p -an -y $video
if ($LASTEXITCODE -ne 0) { throw '生成后台缩略图测试视频失败。' }
$report = Join-Path $reports 'package-ui-test.txt'
if (Test-Path -LiteralPath $report) { Remove-Item -LiteralPath $report -Force }
$executable = Join-Path $ApplicationDirectory 'WinWallpaper.exe'
$process = Start-Process -FilePath $executable -ArgumentList @('--package-check', ('"' + $reports + '"'), ('"' + $video + '"')) -PassThru -WindowStyle Hidden
try {
    if (-not $process.WaitForExit(30000)) { $process.Kill(); $null = $process.WaitForExit(5000); throw '后台便携包验证超时。' }
    if (Test-Path -LiteralPath $report) { Get-Content -LiteralPath $report -Encoding UTF8 }
    if ($process.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $report) -or
        (Get-Content -LiteralPath $report -Raw -Encoding UTF8) -notmatch 'RESULT PASS') { throw '后台便携包验证失败。' }
} finally { $process.Dispose() }
