param(
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$MediaPrefix,
    [Parameter(Mandatory)][string]$MediaDependencyRoot,
    [Parameter(Mandatory)][string]$Payload
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$mediaCache = Get-Content -LiteralPath (Join-Path $Build 'CMakeCache.txt')
if ($mediaCache -notcontains 'MONTADUO_ENABLE_MLT:BOOL=ON') {
    throw 'The Windows runtime requires an MLT-enabled build.'
}
$qtEntry = $mediaCache | Where-Object { $_.StartsWith('Qt6_DIR:PATH=') } | Select-Object -First 1
if (-not $qtEntry) { throw 'The build does not record its Qt installation.' }
$qtRoot = (Resolve-Path -LiteralPath (Join-Path ($qtEntry -split '=', 2)[1] '../../..')).Path
if (-not (Test-Path -LiteralPath (Join-Path $qtRoot 'bin/windeployqt.exe') -PathType Leaf)) {
    throw 'Cannot find windeployqt in the Qt installation used by this build.'
}
$installedMedia = Get-ChildItem -LiteralPath $MediaPrefix -File -Filter '*.dll'
if (-not ($installedMedia.Name -contains 'mlt-7.dll')) { throw 'MLT runtime DLL is missing.' }
foreach ($directory in @('lib', 'share')) {
    $inputDirectory = Join-Path $MediaPrefix $directory
    $runtimeDirectory = (New-Item -ItemType Directory -Path (Join-Path $payload $directory)).FullName
    foreach ($item in (Get-ChildItem -LiteralPath $inputDirectory -Directory -Filter 'mlt*')) {
        Copy-Item -LiteralPath $item.FullName -Destination (Join-Path $runtimeDirectory $item.Name) -Recurse
    }
}
Copy-Item -LiteralPath $installedMedia.FullName -Destination $payload
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$runtimeDll = & $vswhere -latest -products '*' -find 'VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT\vcruntime140.dll' |
    Select-Object -First 1
if (-not $runtimeDll) { throw 'Visual C++ redistributable DLLs are missing from the build machine.' }
foreach ($dll in (Get-ChildItem -LiteralPath (Split-Path -Parent $runtimeDll) -File -Filter '*.dll')) {
    Copy-Item -LiteralPath $dll.FullName -Destination $payload
}
$dependencyBin = Join-Path $MediaDependencyRoot 'bin'
foreach ($dll in (Get-ChildItem -LiteralPath $dependencyBin -File -Filter '*.dll')) {
    if (-not (Test-Path -LiteralPath (Join-Path $payload $dll.Name))) {
        Copy-Item -LiteralPath $dll.FullName -Destination $payload
    }
}

& (Join-Path $PSScriptRoot 'package-dev.ps1') -Repo $repo -Build $Build -Dest $payload -QtRoot $qtRoot -LaunchTestOnly
$qoffscreen = Join-Path $qtRoot 'plugins/platforms/qoffscreen.dll'
if (Test-Path -LiteralPath $qoffscreen -PathType Leaf) {
    Copy-Item -LiteralPath $qoffscreen -Destination (Join-Path $payload 'platforms/qoffscreen.dll') -Force
}
foreach ($required in @('montaduo-app.exe', 'montaduo-mcp.exe', 'montaduo-cli.exe', 'platforms/qwindows.dll', 'platforms/qoffscreen.dll')) {
    if (-not (Test-Path -LiteralPath (Join-Path $payload $required) -PathType Leaf)) {
        throw "The Windows runtime is missing $required"
    }
}
$requiredModule = Get-ChildItem (Join-Path $payload 'lib') -Recurse -File -Filter '*avformat*.dll'
if (-not $requiredModule) { throw 'The bundled MLT runtime lacks its FFmpeg module.' }
