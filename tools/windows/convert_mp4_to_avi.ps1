<#
  ESP32-S3 AVI 视频转换脚本 (Windows PowerShell 版)
  等价于 tools/linux/convert_mp4_to_avi.sh
  将任意视频转为 MJPEG AVI (兼容本项目的 video_player)

  依赖: ffmpeg, ffprobe
  配置: 同目录下 convert_mp4_to_avi.conf

  用法:
    .\convert_mp4_to_avi.ps1 video.mp4           -> 默认输出 video.avi (可用 APPEND_PARAMS_SUFFIX=1 开启后缀)
    .\convert_mp4_to_avi.ps1 a.mp4 b.mp4         -> 依次转换多个文件
    .\convert_mp4_to_avi.ps1                     -> 批量转换 convert_mp4_to_avi.conf 中的 FILES 列表
    .\convert_mp4_to_avi.ps1 -Check              -> 仅检查 ffmpeg / ffprobe 是否可用
    .\convert_mp4_to_avi.ps1 -Fps 15 -JpegQuality 5 video.mp4 -> 临时覆盖配置参数

  命名规则:
    APPEND_PARAMS_SUFFIX=0 (默认): <原始名>.avi
    APPEND_PARAMS_SUFFIX=1:        <原始名>_<宽>x<高>_<帧率>fps_JQ<质量>.avi
#>
[CmdletBinding(PositionalBinding = $false)]
param(
    [Parameter(Position = 0, ValueFromRemainingArguments = $true)][string[]]$Files,
    [Alias("c")][switch]$Check,
    [string]$Config = "",
    [int]$MaxWidth = 0,
    [int]$MaxHeight = 0,
    [int]$Fps = -1,
    [int]$JpegQuality = 0,
    [int]$EnableAudio = -1,
    [int]$AppendParamsSuffix = -1
)

$ErrorActionPreference = "Stop"

$utf8Encoding = New-Object System.Text.UTF8Encoding($false)
[Console]::OutputEncoding = $utf8Encoding
$OutputEncoding = $utf8Encoding

# ---- 路径 ----
$scriptDir  = Split-Path -Parent $MyInvocation.MyCommand.Path
$toolsDir   = Split-Path -Parent $scriptDir
$projectDir = Split-Path -Parent $toolsDir
$confPath   = if ([string]::IsNullOrWhiteSpace($Config)) {
    Join-Path $scriptDir "convert_mp4_to_avi.conf"
} else {
    $Config
}

# ---- 默认参数 ----
$cfgMaxWidth           = 320
$cfgMaxHeight          = 320
$cfgFps                = 0
$cfgJpegQuality        = 3
$cfgEnableAudio        = 0
$cfgAudioRate          = 16000
$cfgAudioChannels      = 1
$cfgAppendParamsSuffix = 0
$cfgFiles              = New-Object System.Collections.ArrayList

# ---- 加载配置 ----
if (Test-Path -LiteralPath $confPath) {
    $inFiles = $false
    foreach ($raw in Get-Content -LiteralPath $confPath -Encoding UTF8) {
        $line = $raw.Trim()
        if ($inFiles) {
            if ($line -match '^\)') {
                $inFiles = $false
                continue
            }
            if ([string]::IsNullOrWhiteSpace($line) -or $line.StartsWith('#')) {
                continue
            }
            $cleaned = $line.Trim()
            if (($cleaned.StartsWith('"') -and $cleaned.EndsWith('"')) -or
                ($cleaned.StartsWith("'") -and $cleaned.EndsWith("'"))) {
                $cleaned = $cleaned.Substring(1, $cleaned.Length - 2)
            }
            if (-not [string]::IsNullOrWhiteSpace($cleaned)) {
                [void]$cfgFiles.Add($cleaned)
            }
            continue
        }

        if ([string]::IsNullOrWhiteSpace($line) -or $line.StartsWith('#')) { continue }
        if ($line -match '^MAX_WIDTH\s*=\s*(\d+)')      { $cfgMaxWidth      = [int]$matches[1]; continue }
        if ($line -match '^MAX_HEIGHT\s*=\s*(\d+)')     { $cfgMaxHeight     = [int]$matches[1]; continue }
        if ($line -match '^FPS\s*=\s*(\d+)')            { $cfgFps           = [int]$matches[1]; continue }
        if ($line -match '^JPEG_QUALITY\s*=\s*(\d+)')   { $cfgJpegQuality   = [int]$matches[1]; continue }
        if ($line -match '^ENABLE_AUDIO\s*=\s*(\d+)')   { $cfgEnableAudio   = [int]$matches[1]; continue }
        if ($line -match '^AUDIO_RATE\s*=\s*(\d+)')           { $cfgAudioRate          = [int]$matches[1]; continue }
        if ($line -match '^AUDIO_CHANNELS\s*=\s*(\d+)')       { $cfgAudioChannels      = [int]$matches[1]; continue }
        if ($line -match '^APPEND_PARAMS_SUFFIX\s*=\s*(\d+)') { $cfgAppendParamsSuffix = [int]$matches[1]; continue }
        if ($line -match '^FILES\s*=\s*\(')                   { $inFiles = $true; continue }
    }
} else {
    Write-Host "[WARN] 未找到 $confPath, 使用默认参数" -ForegroundColor Yellow
}

# 命令行参数覆盖配置文件
if ($MaxWidth -gt 0)           { $cfgMaxWidth           = $MaxWidth }
if ($MaxHeight -gt 0)          { $cfgMaxHeight          = $MaxHeight }
if ($Fps -ge 0)                { $cfgFps                = $Fps }
if ($JpegQuality -gt 0)        { $cfgJpegQuality        = $JpegQuality }
if ($EnableAudio -ge 0)        { $cfgEnableAudio        = $EnableAudio }
if ($AppendParamsSuffix -ge 0) { $cfgAppendParamsSuffix = $AppendParamsSuffix }

# ---- 检查 ffmpeg / ffprobe ----
function Test-FFmpeg {
    $ffmpegCmd  = Get-Command ffmpeg -ErrorAction SilentlyContinue
    $ffprobeCmd = Get-Command ffprobe -ErrorAction SilentlyContinue
    if (-not $ffmpegCmd -or -not $ffprobeCmd) {
        Write-Host "[ERROR] 未找到 ffmpeg 或 ffprobe, 请先安装并加入 PATH:" -ForegroundColor Red
        Write-Host "        winget install Gyan.FFmpeg" -ForegroundColor Yellow
        Write-Host "        或 scoop install ffmpeg" -ForegroundColor Yellow
        exit 1
    }
    $savedEA = $ErrorActionPreference
    try {
        $ErrorActionPreference = "Continue"
        $verLine = (& ffmpeg -version 2>&1 | Select-Object -First 1)
    } finally {
        $ErrorActionPreference = $savedEA
    }
    Write-Host "[OK] $verLine" -ForegroundColor Green
    Write-Host "     路径: $($ffmpegCmd.Source)"
}

# ---- 格式化文件大小 ----
function Format-FileSize {
    param([long]$Bytes)
    if ($Bytes -ge 1MB) { return "{0:N2} MB" -f ($Bytes / 1MB) }
    if ($Bytes -ge 1KB) { return "{0:N1} KB" -f ($Bytes / 1KB) }
    return "$Bytes B"
}

# ---- 解析输入路径 ----
function Resolve-InputPath {
    param([string]$RawPath)
    $p = $RawPath.Trim().Trim('"').Trim("'")
    if ([IO.Path]::IsPathRooted($p)) {
        return $p
    }
    if (Test-Path -LiteralPath $p) {
        return (Resolve-Path -LiteralPath $p).Path
    }
    $fromProject = Join-Path $projectDir $p
    if (Test-Path -LiteralPath $fromProject) {
        return (Resolve-Path -LiteralPath $fromProject).Path
    }
    return $p
}

# ---- 转换单个文件 ----
function Convert-OneVideo {
    param([string]$RawInput)

    $inputPath = Resolve-InputPath $RawInput
    if (-not (Test-Path -LiteralPath $inputPath)) {
        Write-Host "[ERROR] 文件不存在: $inputPath" -ForegroundColor Red
        return $false
    }

    $inputDir = Split-Path -Parent $inputPath
    if ([string]::IsNullOrEmpty($inputDir)) { $inputDir = (Get-Location).Path }

    Write-Host "============================================"
    Write-Host "  输入: $inputPath"

    # 获取输入视频信息
    $inW = "?"
    $inH = "?"
    $inFpsText = "?"
    $inFpsNum = $null

    $savedEA = $ErrorActionPreference
    try {
        $ErrorActionPreference = "Continue"
        $probeLine = (& ffprobe -v quiet -select_streams v:0 `
            -show_entries stream=width,height,r_frame_rate `
            -of csv=p=0 $inputPath 2>$null | Select-Object -First 1)
    } finally {
        $ErrorActionPreference = $savedEA
    }

    if (-not [string]::IsNullOrWhiteSpace($probeLine)) {
        $parts = $probeLine.Trim() -split ','
        if ($parts.Count -ge 3) {
            $inW = $parts[0].Trim()
            $inH = $parts[1].Trim()
            $rawFps = $parts[2].Trim()
            if ($rawFps -match '^(\d+(?:\.\d+)?)/(\d+(?:\.\d+)?)$') {
                $num = [double]$matches[1]
                $den = [double]$matches[2]
                if ($den -ne 0) {
                    $inFpsNum = $num / $den
                    $inFpsText = "{0:0.#}" -f $inFpsNum
                } else {
                    $inFpsText = $rawFps
                }
            } elseif ($rawFps -match '^\d+(?:\.\d+)?$') {
                $inFpsNum = [double]$rawFps
                $inFpsText = "{0:0.#}" -f $inFpsNum
            } else {
                $inFpsText = $rawFps
            }
        }
    }

    Write-Host "  原始: ${inW}x${inH}, ${inFpsText} fps"

    # 确定有效帧率
    if ($cfgFps -gt 0) {
        $effectiveFps = "$cfgFps"
    } elseif ($null -ne $inFpsNum) {
        $effectiveFps = [string][int][math]::Round($inFpsNum)
    } else {
        $effectiveFps = "0"
    }

    # 构建输出文件名
    $baseName = [IO.Path]::GetFileNameWithoutExtension($inputPath)
    if ($cfgAppendParamsSuffix -eq 1) {
        $cleanBase = [regex]::Replace($baseName, '_\d+x\d+_\d+fps(_JQ\d+)?$', '')
        $outName = "{0}_{1}x{2}_{3}fps_JQ{4}.avi" -f $cleanBase, $cfgMaxWidth, $cfgMaxHeight, $effectiveFps, $cfgJpegQuality
    } else {
        $outName = "$baseName.avi"
    }
    $outputPath = Join-Path $inputDir $outName
    $inPlaceReplace = ($outputPath -ieq $inputPath)
    $ffmpegOutPath = if ($inPlaceReplace) {
        Join-Path $inputDir ("{0}.converting_{1}.avi" -f $baseName, [guid]::NewGuid().ToString("N").Substring(0, 8))
    } else {
        $outputPath
    }
    Write-Host "  输出: $outputPath"

    # 构建滤镜
    $vf = "scale=${cfgMaxWidth}:${cfgMaxHeight}:force_original_aspect_ratio=decrease,pad=${cfgMaxWidth}:${cfgMaxHeight}:(ow-iw)/2:(oh-ih)/2:black"
    Write-Host "  滤镜: 缩放至 ${cfgMaxWidth}x${cfgMaxHeight} (保持比例+黑边)"

    # 构建 ffmpeg 参数
    $ffArgs = New-Object System.Collections.ArrayList
    [void]$ffArgs.Add("-hide_banner")
    [void]$ffArgs.Add("-y")
    [void]$ffArgs.Add("-i"); [void]$ffArgs.Add($inputPath)

    # 视频编码
    [void]$ffArgs.Add("-vcodec"); [void]$ffArgs.Add("mjpeg")
    [void]$ffArgs.Add("-q:v");    [void]$ffArgs.Add("$cfgJpegQuality")
    Write-Host "  编码: MJPEG, 质量=$cfgJpegQuality"

    # 帧率
    if ($cfgFps -gt 0) {
        [void]$ffArgs.Add("-r"); [void]$ffArgs.Add("$cfgFps")
        Write-Host "  帧率: ${cfgFps} fps (覆盖原始)"
    } else {
        Write-Host "  帧率: 保持原始"
    }

    # 滤镜
    [void]$ffArgs.Add("-vf"); [void]$ffArgs.Add($vf)

    # 音频
    if ($cfgEnableAudio -eq 1) {
        [void]$ffArgs.Add("-acodec"); [void]$ffArgs.Add("pcm_s16le")
        [void]$ffArgs.Add("-ar");     [void]$ffArgs.Add("$cfgAudioRate")
        [void]$ffArgs.Add("-ac");     [void]$ffArgs.Add("$cfgAudioChannels")
        Write-Host "  音频: PCM ${cfgAudioRate}Hz ${cfgAudioChannels}ch"
    } else {
        [void]$ffArgs.Add("-an")
        Write-Host "  音频: 无"
    }

    [void]$ffArgs.Add($ffmpegOutPath)

    # 执行转换
    Write-Host "--------------------------------------------"
    $ffExit = 0
    $savedEA = $ErrorActionPreference
    try {
        $ErrorActionPreference = "Continue"
        & ffmpeg @ffArgs 2>&1 | ForEach-Object {
            $s = "$_"
            if ($s -match 'frame=|Output|error|Error') {
                Write-Host $s
            }
        }
        $ffExit = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $savedEA
    }

    if ($ffExit -eq 0 -and (Test-Path -LiteralPath $ffmpegOutPath)) {
        if ($inPlaceReplace) {
            Move-Item -LiteralPath $ffmpegOutPath -Destination $outputPath -Force
        }
        $sizeStr = Format-FileSize (Get-Item -LiteralPath $outputPath).Length
        $savedEA = $ErrorActionPreference
        try {
            $ErrorActionPreference = "Continue"
            $frames = (& ffprobe -v quiet -select_streams v:0 `
                -show_entries stream=nb_frames -of csv=p=0 $outputPath 2>$null | Select-Object -First 1)
        } finally {
            $ErrorActionPreference = $savedEA
        }
        if ([string]::IsNullOrWhiteSpace($frames)) { $frames = "?" } else { $frames = $frames.Trim() }
        Write-Host "--------------------------------------------"
        Write-Host "[OK] $outputPath ($sizeStr, $frames 帧)" -ForegroundColor Green
        return $true
    } else {
        if ($inPlaceReplace -and (Test-Path -LiteralPath $ffmpegOutPath)) {
            Remove-Item -LiteralPath $ffmpegOutPath -Force -ErrorAction SilentlyContinue
        }
        Write-Host "[ERROR] 转换失败 (exit=$ffExit)" -ForegroundColor Red
        return $false
    }
}

# ---- 主入口 ----
if ($Check) {
    Test-FFmpeg
    exit 0
}

Test-FFmpeg

$targetFiles = New-Object System.Collections.ArrayList
if ($Files -and $Files.Count -gt 0) {
    foreach ($f in $Files) {
        if (-not [string]::IsNullOrWhiteSpace($f)) {
            [void]$targetFiles.Add($f)
        }
    }
} else {
    foreach ($f in $cfgFiles) {
        [void]$targetFiles.Add($f)
    }
}

if ($targetFiles.Count -eq 0) {
    Write-Host "[INFO] FILES 列表为空, 请编辑 $confPath 添加文件路径" -ForegroundColor Yellow
    Write-Host "       或直接运行: .\convert_mp4_to_avi.ps1 video.mp4" -ForegroundColor Yellow
    exit 0
}

$failed = 0
foreach ($f in $targetFiles) {
    if (-not (Convert-OneVideo $f)) {
        $failed++
    }
}

Write-Host ""
if ($failed -eq 0) {
    Write-Host "全部完成! 将 .avi 文件复制到 SD 卡即可" -ForegroundColor Green
    exit 0
} else {
    Write-Host "[WARN] 有 $failed 个文件转换失败" -ForegroundColor Red
    exit 1
}
