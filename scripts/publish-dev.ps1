param(
    [string]$Build = '',
    [string]$MediaPrefix = '',
    [string]$MediaDependencyRoot = ''
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
if (-not $Build) { $Build = Join-Path $repo 'build/windows-msvc-x64-release' }
$Build = (Resolve-Path -LiteralPath $Build).Path
$root = Join-Path (Split-Path -Parent $repo) 'bgxiong-00-release/dev-bgxiong-montaduo'
$generations = Join-Path $root '.builds'
[IO.Directory]::CreateDirectory($generations) | Out-Null

$lock = [IO.File]::Open((Join-Path $root '.publish.lock'), 'OpenOrCreate', 'Write', 'None')
try {
    $generation = [Guid]::NewGuid().ToString('N')
    $payload = (New-Item -ItemType Directory -Path (Join-Path $generations $generation)).FullName
    $cache = Get-Content -LiteralPath (Join-Path $Build 'CMakeCache.txt')
    if (-not $MediaPrefix) {
        $mlt = $cache | Where-Object { $_.StartsWith('MLT_LIBRARY:FILEPATH=') } | Select-Object -First 1
        if (-not $mlt) { throw 'Configure the Windows build with MLT enabled before publishing.' }
        $MediaPrefix = Split-Path -Parent (Split-Path -Parent $mlt.Split('=', 2)[1])
    }
    if (-not $MediaDependencyRoot) {
        $thirdParty = $cache | Where-Object { $_ -match '^MONTADUO_THIRD_PARTY:[^=]+=' } | Select-Object -First 1
        if (-not $thirdParty) { throw 'Pass -MediaDependencyRoot for this MLT build.' }
        $MediaDependencyRoot = Join-Path $thirdParty.Split('=', 2)[1] 'vcpkg-ffmpeg-9.0.2-install/x64-windows'
    }
    $MediaPrefix = (Resolve-Path -LiteralPath $MediaPrefix).Path
    $MediaDependencyRoot = (Resolve-Path -LiteralPath $MediaDependencyRoot).Path

    $commit = (& git -C $repo rev-parse HEAD).Trim()
    if ($LASTEXITCODE) { throw 'Cannot identify the source revision.' }
    $dirty = [bool](& git -C $repo status --porcelain)
    if ($LASTEXITCODE) { throw 'Cannot read the source status.' }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw 'Visual Studio C++ Build Tools are required.' }
    $vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
    $cmake = (Get-Command cmake.exe -ErrorAction Stop).Source
    $buildCommand = 'call "{0}" && "{1}" --build "{2}" --target montaduo-app montaduo-cli montaduo-mcp' -f $vcvars, $cmake, $Build
    & $env:ComSpec /d /c $buildCommand
    if ($LASTEXITCODE) { throw "MontaDuo build failed ($LASTEXITCODE)." }

    & (Join-Path $PSScriptRoot 'stage-windows-runtime.ps1') -Build $Build -MediaPrefix $MediaPrefix -MediaDependencyRoot $MediaDependencyRoot -Payload $payload
    if ((& git -C $repo rev-parse HEAD).Trim() -ne $commit) { throw 'Source revision changed during publication.' }

    $exe = Join-Path $payload 'montaduo-app.exe'
    $required = @(Get-ChildItem -LiteralPath $payload -Recurse -File |
        Where-Object { $_.Extension -eq '.dll' -or $_.Name -in @('montaduo-app.exe', 'actions.json') } |
        ForEach-Object { [IO.Path]::GetRelativePath($payload, $_.FullName).Replace('\', '/') })
    $receipt = [ordered]@{
        schemaVersion = 1
        sourceCommit = $commit
        sourceDirty = $dirty
        executableSha256 = (Get-FileHash -LiteralPath $exe).Hash.ToLowerInvariant()
        requiredFiles = $required
    }
    [IO.File]::WriteAllText((Join-Path $payload 'montaduo.build.json'), ($receipt | ConvertTo-Json))
    $launcher = Get-Item -LiteralPath (Join-Path $repo 'bgxiong-montaduo-启动.cmd')
    Copy-Item -LiteralPath $launcher.FullName -Destination $root -Force

    $pointer = Join-Path $root 'current.txt'
    $temporary = Join-Path $root ('.current-' + $generation)
    [IO.File]::WriteAllText($temporary, $generation + [Environment]::NewLine)
    [IO.File]::Move($temporary, $pointer, $true)
    $register = Join-Path $repo 'scripts/register-mcp.ps1'
    if (Test-Path -LiteralPath $register) {
        & $register -PackageRoot $payload
        if ($LASTEXITCODE) { throw "MCP registration failed ($LASTEXITCODE)." }
    }
    Write-Output "Published MontaDuo $commit ($($receipt.executableSha256)): $exe"
} finally {
    $lock.Dispose()
}
