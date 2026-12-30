# Downloads the build tools, llama.cpp and a default model, builds DAN,
# and installs it for the current user. No administrator rights are needed.
param(
  [switch]$Uninstall,
  [switch]$Purge,
  [switch]$SkipModel,
  [switch]$ToolsOnly,
  [string]$ModelUrl = "",
  [string]$Gpu = "auto",
  [string]$LlamaTag = "v1.2.0",
  [switch]$Help
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

function Fail($m) { Write-Host "setup.ps1: $m" -ForegroundColor Red; exit 1 }
function Run($exe, [string[]]$a) {
  & $exe @a | Out-Host
  if ($LASTEXITCODE -ne 0) { Fail "$exe failed with exit code $LASTEXITCODE." }
}
function SizeOf($p) { if (Test-Path -LiteralPath $p) { (Get-Item -LiteralPath $p).Length } else { 0 } }
function Header($lines, $name) {
  $v = ''
  foreach ($l in $lines) {
    if ($l -match "^${name}:\s*(.+?)\s*$") { $v = $Matches[1].Trim('"') }
  }
  return $v
}
# Downloads a file, resuming after interruptions, and checks it before keeping it.
function Fetch($url, $file, $sha, [switch]$Model) {
  $part = "$file.part"
  $tries = 0
  while ($true) {
    $headers = @(& curl.exe -sLI --connect-timeout 20 --max-time 30 $url)
    $code = $LASTEXITCODE
    $status = 0
    foreach ($l in $headers) { if ($l -match '^HTTP/\S+\s+(\d+)') { $status = [int]$Matches[1] } }
    if ($code -eq 0 -and $status -lt 400) { break }
    if ($status -in 401, 404, 410) { Fail "Could not download $url (HTTP $status)." }
    if ($status -ge 400 -and $status -lt 500 -and $status -notin 408, 429) { $headers = @(); break }
    $tries++
    if ($tries -ge 6) { Fail "Could not reach $url. Check the network connection and run setup again." }
    Start-Sleep -Seconds ($tries * 2)
  }
  $total = [long]0
  $len = Header $headers 'content-length'
  if ($len -match '^\d+$') { $total = [long]$len }
  if ($url -match '^https://(huggingface\.co|hf\.co)/') {
    $len = Header $headers 'x-linked-size'
    if ($len -match '^\d+$') { $total = [long]$len }
    $tag = Header $headers 'x-linked-etag'
    if (-not $sha -and $tag -match '^[0-9a-fA-F]{64}$') { $sha = $tag }
  }
  $id = "$url $total $sha"
  if ((SizeOf $part) -gt 0) {
    $info = "$part.info"
    if ((Test-Path -LiteralPath $info) -and ([IO.File]::ReadAllText($info).Trim() -ne $id)) { Remove-Item -LiteralPath $part }
    elseif ($total -gt 0 -and (SizeOf $part) -gt $total) { Remove-Item -LiteralPath $part }
  }
  WriteText "$part.info" $id
  for ($round = 1; ; $round++) {
    $tries = 0
    while ($total -eq 0 -or (SizeOf $part) -lt $total) {
      $before = SizeOf $part
      & curl.exe -fL --connect-timeout 20 --speed-limit 1000 --speed-time 60 -C - -o $part $url | Out-Host
      $code = $LASTEXITCODE
      $after = SizeOf $part
      if ($code -eq 0 -and ($total -eq 0 -or $after -ge $total)) { break }
      if ($code -in 33, 36 -and $before -gt 0) { Remove-Item -LiteralPath $part; continue }
      if ($code -eq 23) { Fail "Could not write $part. The disk may be full." }
      if ($after -gt $before + 1MB) { $tries = 0 }
      $tries++
      if ($tries -ge 6) { Fail "The download from $url failed. Run setup again to resume it." }
      Write-Host "The download was interrupted. Resuming in $($tries * 2) seconds..."
      Start-Sleep -Seconds ($tries * 2)
    }
    $bad = ''
    if ($total -gt 0 -and (SizeOf $part) -ne $total) { $bad = 'it has the wrong size' }
    elseif ($Model) {
      $s = [IO.File]::OpenRead($part)
      $b = New-Object byte[] 4
      $n = $s.Read($b, 0, 4)
      $s.Close()
      if ($n -ne 4 -or [Text.Encoding]::ASCII.GetString($b) -ne 'GGUF') { $bad = 'it is not a GGUF model' }
    }
    if (-not $bad -and $sha) {
      Write-Host 'Checking the download...'
      if ((Get-FileHash -LiteralPath $part -Algorithm SHA256).Hash -ne $sha) { $bad = 'it did not match its checksum' }
    }
    if (-not $bad) { break }
    Remove-Item -LiteralPath $part -ErrorAction SilentlyContinue
    if ($round -ge 2) {
      Remove-Item -LiteralPath "$part.info" -ErrorAction SilentlyContinue
      Fail "The download from $url was damaged: $bad."
    }
    Write-Host "The download was damaged ($bad). Downloading it again..."
  }
  Move-Item -Force -LiteralPath $part $file
  Remove-Item -LiteralPath "$part.info" -ErrorAction SilentlyContinue
}
# DAN sees paths on the home drive as /Users/... and other drives as /D:/...
function DanPath($p) {
  $p = $p.Replace('\', '/')
  $d = $p.Substring(0, 1).ToUpper()
  $rest = $p.Substring(2).TrimStart('/').TrimEnd('/')
  if ($d -eq $env:USERPROFILE.Substring(0, 1).ToUpper()) { return "/$rest" }
  if ($rest) { return "/${d}:/$rest" }
  return "/${d}:"
}
function WriteText($file, $text) { [IO.File]::WriteAllText($file, $text, (New-Object Text.UTF8Encoding $false)) }

if ($Help) {
  Write-Host @"
Usage: setup.cmd [-SkipModel] [-ToolsOnly] [-ModelUrl URL] [-Gpu auto|vulkan|off] [-Uninstall [-Purge]]

  (no option)         Download build tools and the model, build and install DAN.
  -SkipModel          Do not download a model.
  -ToolsOnly          Only download the build tools and llama.cpp (used by the release build).
  -ModelUrl URL       Download a different .gguf model.
  -Gpu auto|vulkan|off  GPU support (default auto: Vulkan when a GPU is found).
  -Uninstall          Remove DAN and its build tools. Keeps settings and models.
  -Uninstall -Purge   Also remove DAN settings, user data and models.
"@
  exit 0
}
if ($Purge -and -not $Uninstall) { Fail "-Purge can only be used with -Uninstall." }
$Gpu = $Gpu.ToLower()
if ($Gpu -notin 'auto', 'vulkan', 'off') { Fail "-Gpu must be auto, vulkan or off." }

$repo = $PSScriptRoot
Set-Location $repo
$data = Join-Path $env:LOCALAPPDATA 'matrixchat'
$config = Join-Path $env:APPDATA 'matrixchat'
$models = Join-Path $data 'models'
$app = Join-Path $env:LOCALAPPDATA 'Programs\DAN'
$exe = Join-Path $app 'DAN.exe'
$legacyExe = Join-Path $app 'matrixchat.exe'
$tools = Join-Path $app 'tools'
$start = Join-Path ([Environment]::GetFolderPath('Programs')) 'DAN.lnk'
$desk = Join-Path ([Environment]::GetFolderPath('Desktop')) 'DAN.lnk'

Get-Process matrixchat, DAN -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exe -or $_.Path -eq $legacyExe } | ForEach-Object {
  Fail "DAN is running. Close it and run setup again."
}

if ($Uninstall) {
  foreach ($p in $app, $start, $desk, (Join-Path $data 'install'), (Join-Path $data 'tools')) {
    if (Test-Path $p) { Remove-Item -Recurse -Force $p }
  }
  Write-Host "Removed DAN."
  if ($Purge) {
    foreach ($p in $data, $config) { if (Test-Path $p) { Remove-Item -Recurse -Force $p } }
    Write-Host "Removed $data and $config."
  } else {
    Write-Host "Settings and models were kept in $config and $data."
    Write-Host "To remove them too, run: setup.cmd -Uninstall -Purge"
  }
  exit 0
}

if (-not [Environment]::Is64BitOperatingSystem) { Fail "DAN needs 64-bit Windows." }
New-Item -ItemType Directory -Force $tools, $models | Out-Null

# Portable build tools, unpacked for this user only.
function Tool($name, $url, $sha, $bin) {
  $dir = Join-Path $tools $name
  $path = if ($bin) { Join-Path $dir $bin } else { $dir }
  if (-not (Test-Path $path)) {
    Write-Host "Downloading $name..."
    $zip = Join-Path $tools "$name.zip"
    if (-not (Test-Path $zip)) { Fetch $url $zip $sha }
    if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
    New-Item -ItemType Directory -Force $dir | Out-Null
    & tar.exe -xf $zip -C $dir | Out-Host
    if ($LASTEXITCODE -ne 0) { Remove-Item -Recurse -Force $dir; Fail "Could not unpack $name." }
    Remove-Item $zip
  }
  return $path
}
$llvm = 'llvm-mingw-20261215-ucrt-x86_64'
$cc = Tool 'llvm' "https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/$llvm.zip" `
  '3a8a99a53ba23f48e8f9c41214e3170a97aeb1b0b7d9dd2eb4e2c514669a2797' "$llvm\bin"
$ninja = Tool 'ninja' 'https://github.com/ninja-build/ninja/releases/download/v1.12.1/ninja-win.zip' `
  'f550fec705b6d6ff58f2db3c374c2277a37691678d6aba463adcbb129108467a' ''
$cmake = Tool 'cmake' 'https://github.com/Kitware/CMake/releases/download/v3.31.8/cmake-3.31.8-windows-x86_64.zip' `
  '81aa9964dbabd71fe02e7ec50472fd3ad56138c49944515ece9001efbff8d719' 'cmake-3.31.8-windows-x86_64\bin'
$dirs = @($cc, $ninja, $cmake)
if (-not (Get-Command git.exe -ErrorAction SilentlyContinue)) {
  $dirs += Tool 'git' 'https://github.com/git-for-windows/git/releases/download/v2.56.1.windows.2/MinGit-2.56.1.2-64-bit.zip' `
    'e9a9cad9be796c049d2bf709aadb728d85615011675b8e0c67548bda66f30d28' 'cmd'
}
$env:PATH = ($dirs -join ';') + ';' + $env:PATH

if (-not (Test-Path vendor\llama.cpp\CMakeLists.txt)) {
  Write-Host "Fetching llama.cpp $LlamaTag..."
  New-Item -ItemType Directory -Force vendor | Out-Null
  Run git.exe @('clone', '--depth', '1', '--branch', $LlamaTag, 'https://github.com/ggml-org/llama.cpp', 'vendor/llama.cpp')
}

if ($ToolsOnly) {
  New-Item -ItemType Directory -Force $data | Out-Null
  WriteText (Join-Path $data 'tools') (($dirs -join "`n") + "`n")
  Write-Host "Build tools are ready."
  exit 0
}

if (-not $SkipModel) {
  $custom = [bool]$ModelUrl
  if (-not $custom) { $ModelUrl = 'https://huggingface.co/LiquidAI/LFM3-1.7B-GGUF/resolve/main/LFM3-1.7B-Q4_K_M.gguf' }
  $name = ($ModelUrl -split '[?#]')[0].Split('/')[-1]
  if (-not $name) { Fail "Cannot determine a file name from $ModelUrl" }
  $file = Join-Path $models $name
  $have = Get-ChildItem $models -Filter *.gguf -File | Select-Object -First 1
  if (Test-Path $file) { Write-Host "Using existing model $file" }
  elseif ($have -and -not $custom) { Write-Host "Using existing model $($have.FullName)" }
  else {
    Write-Host "Downloading $ModelUrl..."
    Fetch $ModelUrl $file '' -Model
  }
}

# A build folder from another compiler cannot be reused.
$cache = Join-Path $repo 'build\CMakeCache.txt'
$cxx = (Join-Path $cc 'clang++.exe').Replace('\', '/')
if ((Test-Path $cache) -and -not (Select-String -Path $cache -SimpleMatch $cxx -Quiet)) {
  Remove-Item -Recurse -Force (Join-Path $repo 'build')
}
# Whether an NVIDIA, AMD or Intel GPU has a Vulkan driver.
function HasGpu {
  if (-not (Test-Path (Join-Path $env:SystemRoot 'System32\vulkan-1.dll'))) { return $false }
  $cards = @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | Where-Object { $_.PNPDeviceID -match 'VEN_(10DE|1002|8086)' })
  if (-not $cards) { return $false }
  $class = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}'
  foreach ($k in Get-ChildItem $class -ErrorAction SilentlyContinue) {
    $p = Get-ItemProperty $k.PSPath -ErrorAction SilentlyContinue
    if ($p.MatchingDeviceId -match 'VEN_(10DE|1002|8086)' -and $p.VulkanDriverName) { return $true }
  }
  $legacy = Get-Item 'HKLM:\SOFTWARE\Khronos\Vulkan\Drivers' -ErrorAction SilentlyContinue
  return [bool]($legacy -and $legacy.ValueCount -gt 0)
}
$gpuBuild = $Gpu
$autoGpu = $false
if ($gpuBuild -eq 'auto') {
  $gpuBuild = 'off'
  $cfg = Join-Path $config 'config'
  if ((Test-Path $cfg) -and (Select-String -Path $cfg -Pattern '^x\.gpu=off\s*$' -Quiet)) { }
  elseif (HasGpu) {
    $gpuBuild = 'vulkan'
    $autoGpu = $true
    Write-Host "Found a GPU. Building DAN with GPU support..."
  }
}

function BuildDan($kind) {
  # --log-level=WARNING hides the thousands of "Performing Test ... - Success" lines.
  & cmake.exe --log-level=WARNING -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DMATRIXCHAT_GPU=$kind" -DGGML_CCACHE=OFF `
    "-DCMAKE_C_COMPILER=$((Join-Path $cc 'clang.exe').Replace('\', '/'))" "-DCMAKE_CXX_COMPILER=$cxx" `
    "-DCMAKE_RC_COMPILER=$((Join-Path $cc 'windres.exe').Replace('\', '/'))" `
    "-DCMAKE_MAKE_PROGRAM=$((Join-Path $ninja 'ninja.exe').Replace('\', '/'))" | Out-Host
  if ($LASTEXITCODE -ne 0) { return $false }
  & cmake.exe --build build --target matrixchat | Out-Host
  return $LASTEXITCODE -eq 0
}
Write-Host "Building DAN..."
if (-not (BuildDan $gpuBuild)) {
  if (-not $autoGpu) { Fail "The build failed." }
  Write-Host "Could not build GPU support. Building DAN for the CPU instead..."
  if (-not (BuildDan 'off')) { Fail "The build failed." }
}
$built = Join-Path $repo 'build\matrixchat.exe'
if (-not (Test-Path $built)) { Fail "Build did not produce build\matrixchat.exe." }

Copy-Item -Force $built $exe
foreach ($old in $legacyExe, "$legacyExe.previous", "$legacyExe.old") { if (Test-Path $old) { Remove-Item -Force $old } }
foreach ($old in "$exe.previous", "$exe.old") { if (Test-Path $old) { Remove-Item -Force $old } }

# Remember the tools and where this copy came from so /update can rebuild DAN.
WriteText (Join-Path $data 'tools') (($dirs -join "`n") + "`n")
# DAN does not need to try adding GPU support on its own after this.
WriteText (Join-Path $data 'gpu-build') ''
$install = Join-Path $data 'install'
if (Test-Path $install) { Remove-Item $install }
if (Test-Path (Join-Path $repo '.git')) {
  $ErrorActionPreference = 'Continue'
  $branch = git.exe symbolic-ref --quiet --short HEAD 2>$null
  $commit = git.exe rev-parse HEAD 2>$null
  if ($branch -and $commit) {
    $remote = git.exe config --get "branch.$branch.remote" 2>$null
    $up = "$(git.exe config --get "branch.$branch.merge" 2>$null)" -replace '^refs/heads/', ''
    if (-not $remote -or $remote -eq '.') { $remote = 'origin'; $up = $branch }
    if (-not $up) { $up = $branch }
    WriteText $install "repo=$(DanPath $repo)`nbranch=$branch`nremote=$remote`nupstream=$up`ncommit=$commit`nprevious=`n"
  }
  $ErrorActionPreference = 'Stop'
}

$shell = New-Object -ComObject WScript.Shell
foreach ($l in $start, $desk) {
  $s = $shell.CreateShortcut($l)
  $s.TargetPath = $exe
  $s.WorkingDirectory = $data
  $s.IconLocation = "$exe,0"
  $s.Description = 'Local AI chat'
  $s.Save()
}

Write-Host ""
Write-Host "DAN is installed."
Write-Host "Models are stored in $models"
Write-Host "Open DAN from the Start menu or the desktop shortcut, or run:"
Write-Host "  $exe"
