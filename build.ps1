# 编译或上传当前文件夹的 sketch。默认板卡：M5StampS3
# 用法：.\build.ps1                        # 只编译，产物放在本目录 build\
#       .\build.ps1 -Upload                # 编译并上传，自动查找串口
#       .\build.ps1 -Upload -Port COM11    # 指定串口上传
#       .\build.ps1 -Fqbn m5stack:esp32:m5stack_stamp_s3
#       .\build.ps1 -Quiet                 # 只显示结果，不显示编译过程
# 默认显示完整编译过程（每个源文件的编译命令和警告）。
param(
  [switch]$Upload,
  [switch]$Quiet,
  [string]$Port = "",
  # 历史数据需要 8MB flash 与 default_8MB 分区（LittleFS 1.5MB）
  [string]$Fqbn = "m5stack:esp32:m5stack_stamp_s3:FlashSize=8M,PartitionScheme=default_8MB",
  [string]$BuildPath = ""
)

$ErrorActionPreference = "Stop"

function Get-ArduinoCli {
  $cmd = Get-Command arduino-cli -ErrorAction SilentlyContinue
  if ($cmd) { return $cmd.Source }

  $candidates = @(
    "$env:LOCALAPPDATA\Programs\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe",
    "C:\Program Files\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe"
  )
  foreach ($path in $candidates) {
    if (Test-Path $path) { return $path }
  }
  throw "找不到 arduino-cli：请安装 Arduino IDE 2.x，或把 arduino-cli 加入 PATH"
}

$cli = Get-ArduinoCli
$sketch = $PSScriptRoot
if (-not $BuildPath) { $BuildPath = Join-Path $sketch "build" }

if ($Upload -and -not $Port) {
  $json = & $cli board list --format json 2>$null
  $entries = @()
  if ($json) {
    $data = $json | ConvertFrom-Json
    $entries = if ($data.detected_ports) { $data.detected_ports } else { $data }
  }

  # 优先选 board list 里 FQBN 精确匹配的串口
  $exact = @($entries |
    Where-Object { $_.port.address -and ($_.matching_boards | Where-Object { $_.fqbn -eq $Fqbn }) } |
    ForEach-Object { $_.port.address })

  # 否则退回到任意已识别的串口
  $family = @($entries |
    Where-Object { $_.port.address -and $_.matching_boards } |
    ForEach-Object { $_.port.address })

  # if 表达式会把单元素数组展开成字符串，用 @() 保持数组类型
  $candidates = @(if ($exact.Count -gt 0) { $exact } else { $family })

  if ($candidates.Count -eq 1) {
    $Port = $candidates[0]
  } elseif ($candidates.Count -gt 1) {
    Write-Host "检测到多个候选串口：$($candidates -join ', ')"
    throw "无法确定用哪个，请用 -Port 指定，例如：.\build.ps1 -Upload -Port COM11"
  } else {
    throw "没有检测到串口。插上板子后重试，或用 -Port COMx 指定"
  }
}

Write-Host "工程：$sketch"
Write-Host "目标板：$Fqbn"
Write-Host "输出目录：$BuildPath"
if ($Upload) { Write-Host "串口：$Port" }

$compileArgs = @("compile", "--fqbn", $Fqbn, "--build-path", $BuildPath)
if ($Upload) { $compileArgs += @("--upload", "-p", $Port) }
# -v 让 arduino-cli 打印每个源文件的编译命令和警告
if (-not $Quiet) { $compileArgs += "-v" }
$compileArgs += $sketch

# 逐行转发，避免 PowerShell 缓冲导致输出延迟
& $cli @compileArgs 2>&1 | ForEach-Object { Write-Host $_ }
exit $LASTEXITCODE
