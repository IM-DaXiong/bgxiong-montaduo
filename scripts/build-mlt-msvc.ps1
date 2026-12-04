param(
  [string]$VcpkgRoot = (Join-Path $PSScriptRoot '../build/third-party/vcpkg'),
  [string]$VcpkgInstalled = (Join-Path $VcpkgRoot 'installed'),
  [string]$Src = (Join-Path $PSScriptRoot '../build/third-party/src/mlt'),
  [string]$Prefix = (Join-Path $PSScriptRoot '../build/third-party/prefix/mlt'),
  [string]$BuildDir = (Join-Path $PSScriptRoot '../build/third-party/build/mlt')
)
$ErrorActionPreference = "Stop"
function Get-VsInstallPath {
  (& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1).Trim()
}
$vsInstall = Get-VsInstallPath
function VsDev {
  $script = Join-Path $vsInstall "Common7\Tools\Launch-VsDevShell.ps1"
  & $script -Arch amd64 -HostArch amd64 | Out-Null
}
VsDev
$VcpkgRoot = (Resolve-Path -LiteralPath $VcpkgRoot).Path
$VcpkgInstalled = (Resolve-Path -LiteralPath $VcpkgInstalled).Path
if (-not (Test-Path "$VcpkgInstalled\x64-windows\lib\avcodec.lib")) {
  Write-Error "vcpkg ffmpeg is not installed yet under $VcpkgInstalled"
}
$tripletRoot = Join-Path $VcpkgInstalled 'x64-windows'
$pkgconf = Join-Path $tripletRoot 'tools/pkgconf/pkgconf.exe'
if (-not (Test-Path (Join-Path $tripletRoot 'lib/pkgconfig/libebur128.pc')) -or -not (Test-Path $pkgconf)) {
  throw 'Install libebur128:x64-windows and pkgconf:x64-windows in the build toolchain before compiling MLT.'
}
$env:PKG_CONFIG_PATH = Join-Path $tripletRoot 'lib/pkgconfig'
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null
$cmake = Join-Path $vsInstall "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if (-not (Test-Path -LiteralPath $cmake)) { $cmake = "cmake" }
$args = @(
  "-S", $Src, "-B", $BuildDir, "-G", "Ninja",
  "-DCMAKE_BUILD_TYPE=Release",
  "-DCMAKE_INSTALL_PREFIX=$Prefix",
  "-DCMAKE_TOOLCHAIN_FILE=$VcpkgRoot\scripts\buildsystems\vcpkg.cmake",
  "-DVCPKG_INSTALLED_DIR=$VcpkgInstalled",
  "-DVCPKG_TARGET_TRIPLET=x64-windows",
  "-DVCPKG_MANIFEST_MODE=OFF",
  "-DPKG_CONFIG_EXECUTABLE=$pkgconf",
  "-DWINDOWS_DEPLOY=ON",
  "-DBUILD_TESTING=OFF",
  "-DCLANG_FORMAT=OFF",
  "-DMOD_AVFORMAT=ON",
  "-DMOD_XML=ON",
  "-DMOD_SDL2=ON",
  "-DMOD_PLUS=ON",
  "-DMOD_QT=OFF", "-DMOD_QT6=OFF",
  "-DMOD_GLAXNIMATE=OFF", "-DMOD_GLAXNIMATE_QT6=OFF",
  "-DMOD_GDK=OFF", "-DMOD_GTK2=OFF",
  "-DMOD_JACKRACK=OFF", "-DMOD_OPENCV=OFF",
  "-DMOD_RTAUDIO=OFF", "-DMOD_SOX=OFF", "-DMOD_VORBIS=OFF",
  "-DMOD_PLUSGPL=OFF", "-DMOD_DECKLINK=OFF", "-DMOD_FREI0R=OFF",
  "-DMOD_MOVIT=OFF", "-DMOD_RUBBERBAND=OFF", "-DMOD_SDL1=OFF",
  "-DMOD_OPENFX=OFF", "-DMOD_PLACEBO=OFF", "-DMOD_RNNOISE=OFF",
  "-DMOD_SPATIALAUDIO=OFF", "-DMOD_VIDSTAB=OFF", "-DMOD_RESAMPLE=OFF",
  "-DMOD_NORMALIZE=OFF", "-DMOD_KDENLIVE=OFF", "-DMOD_OLDFILM=OFF",
  "-DMOD_XINE=OFF", "-DMOD_NDI=OFF",
  "-DSWIG_PYTHON=OFF", "-DSWIG_CSHARP=OFF", "-DSWIG_JAVA=OFF",
  "-DSWIG_LUA=OFF", "-DSWIG_PERL=OFF", "-DSWIG_PHP=OFF",
  "-DSWIG_RUBY=OFF", "-DSWIG_TCL=OFF", "-DSWIG_NODEJS=OFF"
)
Write-Output "Configuring MLT into $BuildDir, prefix $Prefix"
& $cmake @args
if ($LASTEXITCODE -ne 0) { throw "MLT configure failed" }
& $cmake --build $BuildDir --parallel 8
if ($LASTEXITCODE -ne 0) { throw "MLT build failed" }
& $cmake --install $BuildDir
if ($LASTEXITCODE -ne 0) { throw "MLT install failed" }
Write-Output "MLT installed to $Prefix"
Get-ChildItem $Prefix -Recurse -Include 'mlt.dll','mlt-7.dll','avformat.dll' -ErrorAction SilentlyContinue | Select-Object FullName, Length

