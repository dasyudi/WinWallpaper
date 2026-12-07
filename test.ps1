param([switch]$SkipBuild, [switch]$Interactive)
$ErrorActionPreference = 'Stop'
if (-not $Interactive) {
    & (Join-Path $PSScriptRoot 'test-background.ps1') -SkipBuild:$SkipBuild
    return
}
if (-not $SkipBuild) { & (Join-Path $PSScriptRoot 'build.ps1') }
if (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) {
    throw '测试需要已安装的 FFmpeg 7 或更新版本：https://ffmpeg.org/download.html'
}
$artifactDirectory = Join-Path $PSScriptRoot 'artifacts'
$reportDirectory = Join-Path $artifactDirectory 'smoke'
$gpuReport = Join-Path $reportDirectory 'gpu-sample.json'
$video = Join-Path $artifactDirectory '测试 视频 #1.mp4'
New-Item -ItemType Directory -Path $reportDirectory -Force | Out-Null
if (Test-Path -LiteralPath $gpuReport) { Remove-Item -LiteralPath $gpuReport -Force }
& ffmpeg -hide_banner -loglevel error -f lavfi -i 'testsrc2=size=1920x1080:rate=30' -f lavfi -i 'sine=frequency=440:sample_rate=48000' -t 8 -c:v libx264 -preset ultrafast -crf 25 -pix_fmt yuv420p -c:a aac -movflags +faststart -y $video
if ($LASTEXITCODE -ne 0) { throw '生成测试视频失败。' }
$processArgs = @('--smoke-test', ('"' + $video + '"'), '--output', ('"' + $reportDirectory + '"'))
$process = Start-Process -FilePath (Join-Path $PSScriptRoot 'build\Release\WinWallpaper.Core.exe') -ArgumentList $processArgs -PassThru -WindowStyle Hidden
$gpuCollected = $false
$deadline = (Get-Date).AddSeconds(160)
$report = Join-Path $reportDirectory 'smoke-test.txt'
while (-not $process.HasExited -and (Get-Date) -lt $deadline) {
    if (-not $gpuCollected -and (Test-Path -LiteralPath $report) -and (Select-String -LiteralPath $report -Pattern "MEASUREMENT_START PID=$($process.Id)" -Quiet)) {
        $gpuStats = Get-CimInstance -ClassName Win32_PerfFormattedData_GPUPerformanceCounters_GPUEngine -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -like "pid_$($process.Id)_*" -and $_.UtilizationPercentage -gt 0 } |
            Select-Object Name,UtilizationPercentage
        [pscustomobject]@{ ProcessId = $process.Id; CapturedAt = (Get-Date).ToString('o'); Engines = @($gpuStats) } |
            ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $gpuReport -Encoding utf8
        $gpuCollected = $true
    }
    $null = $process.WaitForExit(1000)
}
if (-not $process.HasExited) {
    $process.Kill()
    $null = $process.WaitForExit(5000)
    throw "测试超时，已结束本轮测试进程：$($process.Id)"
}
Get-Content -LiteralPath $report -Encoding UTF8
if ($process.ExitCode -ne 0) { throw "测试失败：$($process.ExitCode)" }
$uiReport = Join-Path $artifactDirectory 'winui-test'
$uiArgs = @('--ui-test', ('"' + $uiReport + '"'), ('"' + $video + '"'))
$ui = Start-Process -FilePath (Join-Path $PSScriptRoot 'build\Release\application\WinWallpaper.exe') -ArgumentList $uiArgs -PassThru -WindowStyle Hidden
try {
    if (-not $ui.WaitForExit(60000)) { throw "WinUI 测试超时，进程 ID：$($ui.Id)" }
    Get-Content -LiteralPath (Join-Path $uiReport 'ui-test.txt') -Encoding UTF8
    if ($ui.ExitCode -ne 0) { throw "WinUI 测试失败：$($ui.ExitCode)" }
} finally {
    # Limit cleanup to helpers created by this test UI, at this exact executable path.
    $corePath = Join-Path $PSScriptRoot 'build\Release\application\WinWallpaper.Core.exe'
    $helpers = Get-CimInstance Win32_Process -Filter "ParentProcessId = $($ui.Id)" -ErrorAction SilentlyContinue |
        Where-Object { $_.ExecutablePath -eq $corePath -and $_.CreationDate -ge $ui.StartTime }
    if (-not $ui.HasExited) { $ui.Kill(); $null = $ui.WaitForExit(5000) }
    foreach ($helper in $helpers) {
        $owned = Get-Process -Id $helper.ProcessId -ErrorAction SilentlyContinue
        if ($owned -and $owned.StartTime -ge $ui.StartTime -and $owned.Path -eq $corePath) {
            if (-not $owned.WaitForExit(2000)) { $owned.Kill(); $null = $owned.WaitForExit(5000) }
            $owned.Dispose()
        }
    }
    $ui.Dispose()
}
