param(
  [string]$Repo = (Split-Path -Parent $PSScriptRoot),
  [string]$Build,
  [string]$Dest,
  [string]$QtRoot,
  [switch]$EnsureBuild,
  [switch]$LaunchTestOnly
)
$ErrorActionPreference = "Stop"
# Only write into the MontaDuo-specific folder. Never overwrite sibling product exes.
$Repo = (Resolve-Path -LiteralPath $Repo).Path
$developmentRoot = Split-Path -Parent $Repo
if (-not $Build) { $Build = Join-Path $Repo "build\windows-msvc-x64-release" }
if (-not $Dest) {
  & (Join-Path $PSScriptRoot 'publish-dev.ps1') -Build $Build
  return
}
$Build = [IO.Path]::GetFullPath($Build)
$thirdParty = $env:MONTADUO_THIRD_PARTY
if (-not $thirdParty) {
  $inRepo = Join-Path $Repo "third-party"
  if (Test-Path -LiteralPath $inRepo) {
    $thirdParty = $inRepo
  } else {
    $thirdParty = Join-Path $developmentRoot "montaduo-third-party"
  }
}

# Resolve by ASCII wildcard: Windows PowerShell 5.1 misreads non-ASCII literals in this UTF-8 file without BOM.
$launcherMatches = @(Get-ChildItem -LiteralPath $Repo -File | Where-Object { $_.Name -like "bgxiong-montaduo-*.cmd" })
if ($launcherMatches.Count -ne 1) { throw "Expected exactly one bgxiong-montaduo-*.cmd launcher in $Repo, found $($launcherMatches.Count)." }
$LauncherName = $launcherMatches[0].Name

function Get-VsWhere {
  Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
}

function Get-VsInstallPath {
  $vswhere = Get-VsWhere
  if (-not (Test-Path $vswhere)) { return $null }
  $p = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  if ($p) { return ([string]$p).Trim() }
  return $null
}

function Get-VsTool([string]$pattern) {
  $vswhere = Get-VsWhere
  if (-not (Test-Path $vswhere)) { return $null }
  $found = & $vswhere -latest -products * -find $pattern | Select-Object -First 1
  if ($found) { return ([string]$found).Trim() }
  return $null
}

function Test-FileInUse([string]$path) {
  if (-not (Test-Path $path)) { return $false }
  $full = [System.IO.Path]::GetFullPath($path)
  $procs = Get-Process -ErrorAction SilentlyContinue | Where-Object {
    $_.Path -and ([System.IO.Path]::GetFullPath($_.Path) -ieq $full)
  }
  return [bool]$procs
}

function Copy-Safe([string]$src, [string]$destPath) {
  $destDir = Split-Path $destPath -Parent
  if ($destDir -and -not (Test-Path $destDir)) {
    New-Item -ItemType Directory -Force -Path $destDir | Out-Null
  }
  if (Test-FileInUse $destPath) {
    $dir = Split-Path $destPath -Parent
    $base = [System.IO.Path]::GetFileNameWithoutExtension($destPath)
    $ext = [System.IO.Path]::GetExtension($destPath)
    $beside = Join-Path $dir ($base + "-new" + $ext)
    Copy-Item $src -Destination $beside -Force
    Write-Output "Destination is running: $destPath. Wrote $beside instead and did not overwrite the running file."
    return $beside
  }
  Copy-Item $src -Destination $destPath -Force
  return $destPath
}

function Find-VCRedist {
  $vswhere = Get-VsWhere
  $candidates = @()
  $inDest = Join-Path $Dest "vc_redist.x64.exe"
  if (Test-Path $inDest) { $candidates += $inDest }
  $inBuild = Join-Path $Build "vc_redist.x64.exe"
  if (Test-Path $inBuild) { $candidates += $inBuild }
  if (Test-Path $vswhere) {
    $found = & $vswhere -latest -products * -find "VC\Redist\MSVC\*\vc_redist.x64.exe"
    if ($found) { $candidates += @($found) }
  }
  foreach ($c in $candidates) {
    if ($c -and (Test-Path $c)) { return $c }
  }
  return $null
}

function Invoke-EnsureBuild {
  $appBuild = Join-Path $Build "montaduo-app.exe"
  if (Test-Path $appBuild) {
    Write-Output "Build output already present: $appBuild"
    return
  }
  Write-Output "Build output missing; configuring and building montaduo-app..."
  $vs = Get-VsInstallPath
  if (-not $vs) { throw "Visual Studio / Build Tools not found; cannot compile automatically." }
  $vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
  if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found at $vcvars" }
  $cmake = Get-VsTool "**\cmake.exe"
  $ninja = Get-VsTool "**\ninja.exe"
  if (-not $cmake) { throw "cmake.exe not found via vswhere." }
  if (-not $ninja) { throw "ninja.exe not found via vswhere." }
  $cmakeDir = Split-Path $cmake -Parent
  $ninjaDir = Split-Path $ninja -Parent
  $cmdPath = Join-Path $env:TEMP "montaduo-ensure-build.cmd"
  $lines = @(
    "@echo off",
    "setlocal EnableExtensions",
    "call `"$vcvars`"",
    "if errorlevel 1 exit /b 1",
    "set `"PATH=$cmakeDir;$ninjaDir;%PATH%`"",
    "cd /d `"$Repo`"",
    "cmake --preset windows-msvc-x64-release -B `"$Build`" `"-DMONTADUO_THIRD_PARTY=$thirdParty`"",
    "if errorlevel 1 exit /b 1",
    "cmake --build `"$Build`" --target montaduo-app",
    "exit /b %ERRORLEVEL%"
  )
  Set-Content -Path $cmdPath -Value $lines -Encoding Ascii
  $p = Start-Process -FilePath "cmd.exe" -ArgumentList @("/c", $cmdPath) -WorkingDirectory $Repo -Wait -PassThru -NoNewWindow
  if ($p.ExitCode -ne 0) { throw "Build failed with exit $($p.ExitCode)" }
  if (-not (Test-Path $appBuild)) { throw "Build finished but montaduo-app.exe is still missing at $appBuild" }
}

New-Item -ItemType Directory -Force -Path $Dest | Out-Null

if ($EnsureBuild) {
  Invoke-EnsureBuild
}

$copied = @()
foreach ($name in @("montaduo-cli.exe","montaduo-mcp.exe","montaduo-app.exe","montaduo-media-bench.exe","montaduo-domain-test.exe")) {
  $src = Join-Path $Build $name
  if (Test-Path $src) {
    Copy-Safe $src (Join-Path $Dest $name)
    $copied += $name
  }
}
$guideMatches = @(Get-ChildItem -LiteralPath (Join-Path $Repo "src\agent") -File -Filter "*.md")
if ($guideMatches.Count -eq 1) { Copy-Item -LiteralPath $guideMatches[0].FullName -Destination $Dest -Force }

$registerScript = Join-Path $Repo "scripts\register-mcp.ps1"
if (Test-Path $registerScript) { Copy-Item $registerScript -Destination $Dest -Force }
$roughContracts = Join-Path $Repo "contracts\roughcut"
if (Test-Path $roughContracts) {
  $contractDest = Join-Path $Dest "contracts\roughcut"
  if (Test-Path $contractDest) { Remove-Item $contractDest -Recurse -Force }
  Copy-Item $roughContracts -Destination $contractDest -Recurse -Force
}
$contract = Join-Path $Repo "extensions\contract"
if (Test-Path $contract) { Copy-Item $contract -Destination (Join-Path $Dest "extensions\contract") -Recurse -Force }

$actionsSrc = Join-Path $Repo "src\ui\shared\actions.json"
if (Test-Path $actionsSrc) {
  Copy-Item $actionsSrc -Destination (Join-Path $Dest "actions.json") -Force
  $copied += "actions.json"
}
$skinsSrc = Join-Path $Repo "src\ui\shared\skins"
if (Test-Path $skinsSrc) {
  $skinsDest = Join-Path $Dest "skins"
  if (Test-Path $skinsDest) { Remove-Item $skinsDest -Recurse -Force }
  Copy-Item $skinsSrc -Destination $skinsDest -Recurse -Force
  $copied += "skins"
}

$qmlModuleSrc = Join-Path $Build "MontaDuo"
if (Test-Path $qmlModuleSrc) {
  $qmlModuleDest = Join-Path $Dest "MontaDuo"
  if (Test-Path $qmlModuleDest) { Remove-Item $qmlModuleDest -Recurse -Force }
  Copy-Item $qmlModuleSrc -Destination $qmlModuleDest -Recurse -Force
  $copied += "MontaDuo"
  # The build-tree qmldir has a "prefer :/qt/qml/MontaDuo/" line. That prefix exists only
  # inside a QTP0001-built exe. If the dest exe is still an older build (or was left running
  # and could not be replaced), prefer would point at a missing qrc path and Main would fail
  # to load. Drop prefer so the packaged folder's .qml files are used.
  $qmldirPath = Join-Path $qmlModuleDest "qmldir"
  if (Test-Path $qmldirPath) {
    $qmlDirLines = Get-Content -Path $qmldirPath | Where-Object { $_ -notmatch "^\s*prefer\s+" }
    Set-Content -Path $qmldirPath -Value $qmlDirLines -Encoding ascii
  }
}

$launcherSrc = Join-Path $Repo $LauncherName
if (Test-Path $launcherSrc) {
  Copy-Item $launcherSrc -Destination (Join-Path $Dest $LauncherName) -Force
  $copied += $LauncherName
}

$redist = Find-VCRedist
$destRedist = Join-Path $Dest "vc_redist.x64.exe"
if ($redist) {
  $srcFull = [System.IO.Path]::GetFullPath($redist)
  $destExists = Test-Path $destRedist
  $destFull = if ($destExists) { [System.IO.Path]::GetFullPath($destRedist) } else { "" }
  if (-not $destExists -or $srcFull -ne $destFull) {
    if (-not $destExists) {
      Copy-Item $redist -Destination $destRedist -Force
    }
  }
}
if (Test-Path $destRedist) {
  $copied += "vc_redist.x64.exe"
}

# windeployqt if UI exists
$app = Join-Path $Dest "montaduo-app.exe"
$qtdir = if ($QtRoot) { $QtRoot } else { Join-Path $thirdParty "qt\6.8.3\msvc2022_64" }
if ((Test-Path $app) -and (Test-Path "$qtdir\bin\windeployqt.exe")) {
  & "$qtdir\bin\windeployqt.exe" --release --qmldir (Join-Path $Repo "src\ui") $app
  if ($LASTEXITCODE -ne 0) { throw "Qt deployment failed with exit $LASTEXITCODE" }
}

$pkgLines = @(
  "copied=$($copied -join ',')",
  "launcher=$LauncherName",
  "vc_redist=$(if (Test-Path $destRedist) { 'vc_redist.x64.exe' } else { 'MISSING' })",
  "start=Double-click $LauncherName to open MontaDuo. If the Visual C++ runtime is missing, the official installer is shown automatically; the app starts after a successful install.",
  "note=Did not modify dev-bgxiong-ai-story."
)
if (Test-Path (Join-Path $Dest "mlt-7.dll")) {
  $pkgLines += "mlt=present (mlt-7.dll + FFmpeg runtime)"
}
$pkgLines | Set-Content -Encoding utf8 (Join-Path $Dest "PACKAGE.txt")
Write-Output "Packaged to $Dest : $($copied -join ', ')"
Write-Output "Did not touch any other folder under bgxiong-00-release."

# Prove the packaged app, not just the build-dir exe, can load the QML module.
$packagedApp = Join-Path $Dest "montaduo-app.exe"
if (-not (Test-Path $packagedApp)) { throw "Packaged montaduo-app.exe is missing at $packagedApp" }
$outLog = Join-Path $Dest "package-self-test.out.txt"
$errLog = Join-Path $Dest "package-self-test.err.txt"
$selfTest = if ($LaunchTestOnly) { "--self-test-launch" } else { "--self-test" }
$proc = Start-Process -FilePath $packagedApp -ArgumentList $selfTest -WorkingDirectory $Dest -Wait -PassThru -WindowStyle Hidden -RedirectStandardOutput $outLog -RedirectStandardError $errLog
$combined = ""
if (Test-Path $outLog) { $combined += (Get-Content $outLog -Raw -ErrorAction SilentlyContinue) }
if (Test-Path $errLog) { $combined += (Get-Content $errLog -Raw -ErrorAction SilentlyContinue) }
Write-Output "packaged-self-test exit=$($proc.ExitCode)"
if ($combined) { Write-Output $combined.TrimEnd() }
if ($combined -match "contains no type named Main") {
  throw "Packaged self-test failed: QML module has no type named Main."
}
if ($combined -notmatch "rootObjects=([1-9][0-9]*)") {
  throw "Packaged self-test failed: rootObjects was not >= 1. See $outLog and $errLog"
}
if ($proc.ExitCode -ne 0) {
  throw "Packaged self-test failed with exit $($proc.ExitCode). See $outLog and $errLog"
}
Write-Output "packaged-self-test: qml root created, no Main-type error."

$newApp = Join-Path $Dest "montaduo-app-new.exe"
if ((Test-Path $newApp) -and ((Get-Item $newApp).LastWriteTime -gt (Get-Item $packagedApp).LastWriteTime)) {
  $outLog2 = Join-Path $Dest "package-self-test-new.out.txt"
  $errLog2 = Join-Path $Dest "package-self-test-new.err.txt"
  $proc2 = Start-Process -FilePath $newApp -ArgumentList $selfTest -WorkingDirectory $Dest -Wait -PassThru -WindowStyle Hidden -RedirectStandardOutput $outLog2 -RedirectStandardError $errLog2
  $combined2 = ""
  if (Test-Path $outLog2) { $combined2 += (Get-Content $outLog2 -Raw -ErrorAction SilentlyContinue) }
  if (Test-Path $errLog2) { $combined2 += (Get-Content $errLog2 -Raw -ErrorAction SilentlyContinue) }
  Write-Output "packaged-self-test-new exit=$($proc2.ExitCode)"
  if ($combined2) { Write-Output $combined2.TrimEnd() }
  if ($combined2 -match "contains no type named Main") { throw "montaduo-app-new.exe self-test failed: no type named Main." }
  if ($combined2 -notmatch "rootObjects=([1-9][0-9]*)") { throw "montaduo-app-new.exe self-test failed: rootObjects was not >= 1." }
  if ($proc2.ExitCode -ne 0) { throw "montaduo-app-new.exe self-test failed with exit $($proc2.ExitCode)." }
  Write-Output "packaged-self-test-new: qml root created, no Main-type error."
}
