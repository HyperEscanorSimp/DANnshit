# Builds DAN for Windows at every CPU level in release/cpu-levels.txt.
# Usage: release\build-windows.ps1 -Gpu off|vulkan -Out DIR
# Run `setup.ps1 -ToolsOnly` first. It downloads the same compiler and build tools that setup.cmd uses.
param(
  [Parameter(Mandatory)][ValidateSet('off', 'vulkan')][string]$Gpu,
  [Parameter(Mandatory)][string]$Out
)
$ErrorActionPreference = 'Stop'

$repo = Split-Path -Parent $PSScriptRoot
Set-Location $repo
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path

$toolList = Join-Path $env:LOCALAPPDATA 'matrixchat\tools'
if (-not (Test-Path $toolList)) { throw "Run setup.ps1 -ToolsOnly first." }
$dirs = @(Get-Content $toolList | Where-Object { $_ })
$env:PATH = ($dirs -join ';') + ';' + $env:PATH
$cc = $dirs[0]
$ninja = $dirs[1]
function Slash($p) { $p.Replace('\', '/') }

# With CCACHE_DIR set (as on GitHub), only files that changed since the cached build are compiled again.
$launch = @()
if ($env:CCACHE_DIR) {
  $ccache = Slash (Get-Command ccache.exe).Source
  $launch = "-DCMAKE_C_COMPILER_LAUNCHER=$ccache", "-DCMAKE_CXX_COMPILER_LAUNCHER=$ccache"
}

$option = @{
  sse4_2 = 'SSE42'; avx = 'AVX'; f16c = 'F16C'; fma = 'FMA'; avx2 = 'AVX2'; bmi2 = 'BMI2'; avx_vnni = 'AVX_VNNI'
  avx512f = 'AVX512'; avx512_vnni = 'AVX512_VNNI'; avx512vbmi = 'AVX512_VBMI'; avx512_bf16 = 'AVX512_BF16'
}
$list = Join-Path $Out "windows-$Gpu.wlist"
Set-Content -Path $list -Value $null -NoNewline

foreach ($line in Get-Content (Join-Path $repo 'release\cpu-levels.txt')) {
  if ($line -match '^\s*(#|$)') { continue }
  $parts = $line.Trim() -split '\s+'
  $level = $parts[0]
  $feats = @($parts | Select-Object -Skip 1)
  if ($env:LEVELS -and (" $($env:LEVELS) " -notlike "* $level *")) { continue }

  $opts = @()
  foreach ($f in $option.Keys) {
    $v = if ($feats -contains $f) { 'ON' } else { 'OFF' }
    $opts += "-DGGML_$($option[$f])=$v"
  }
  # The CPU features DAN checks for, in /proc/cpuinfo names. Some come with others.
  $need = @()
  foreach ($f in $feats) {
    if (-not $option.ContainsKey($f)) { throw "Unknown CPU feature $f" }
    $need += $f
    if ($f -eq 'sse4_2') { $need += 'pni', 'ssse3', 'sse4_1', 'popcnt' }
    if ($f -eq 'avx512f') { $need += 'avx512cd', 'avx512vl', 'avx512dq', 'avx512bw' }
  }

  Write-Host "== $Gpu $level"
  & cmake.exe -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release "-DMATRIXCHAT_GPU=$Gpu" -DGGML_NATIVE=OFF -DGGML_CCACHE=OFF @opts @launch `
    "-DCMAKE_C_COMPILER=$(Slash (Join-Path $cc 'clang.exe'))" "-DCMAKE_CXX_COMPILER=$(Slash (Join-Path $cc 'clang++.exe'))" `
    "-DCMAKE_RC_COMPILER=$(Slash (Join-Path $cc 'windres.exe'))" "-DCMAKE_MAKE_PROGRAM=$(Slash (Join-Path $ninja 'ninja.exe'))" | Out-Host
  if ($LASTEXITCODE -ne 0) { throw "cmake failed for $Gpu $level." }
  & cmake.exe --build build-release --target matrixchat | Out-Host
  if ($LASTEXITCODE -ne 0) { throw "The build failed for $Gpu $level." }
  if ($level -eq 'x64') {
    & cmake.exe --build build-release --target test_overlay | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "The overlay test build failed." }
    $test = Start-Process -FilePath (Join-Path $repo 'build-release\test_overlay.exe') -ArgumentList display -Wait -PassThru
    if ($test.ExitCode -ne 0) { throw "Overlay shortcut conflict tests failed." }
  }

  $exe = Join-Path $repo 'build-release\matrixchat.exe'
  $file = "dan-windows-x86_64-$Gpu-$level.zip"
  $zip = Join-Path $Out $file
  Remove-Item -Force $zip -ErrorAction SilentlyContinue
  & tar.exe -a -cf $zip -C (Split-Path $exe) matrixchat.exe
  if ($LASTEXITCODE -ne 0) { throw "Could not zip $file." }
  Copy-Item -Force $exe (Join-Path $Out "check-windows-$Gpu-$level.exe")
  $sha = (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLower()
  $needs = if ($need.Count) { $need -join ',' } else { '-' }
  Add-Content -Path $list -Value "build $Gpu $level $file $((Get-Item $zip).Length) $sha $needs"
}
