param(
    [string]$Build = '',
    [string]$MediaPrefix = '',
    [string]$MediaDependencyRoot = ''
)

$ErrorActionPreference = 'Stop'

function Get-RelativePath {
    # Windows PowerShell 5.1 runs on .NET Framework, which has no [IO.Path]::GetRelativePath.
    # Behave like that API: normalize both paths, compare case-insensitively on Windows,
    # return '.' when they are the same, and return the full target path when the roots differ.
    param(
        [Parameter(Mandatory = $true)][AllowEmptyString()][string]$RelativeTo,
        [Parameter(Mandatory = $true)][AllowEmptyString()][string]$Path
    )
    if ([string]::IsNullOrEmpty($RelativeTo)) { throw [ArgumentException]::new('RelativeTo must not be empty.', 'RelativeTo') }
    if ([string]::IsNullOrEmpty($Path)) { throw [ArgumentException]::new('Path must not be empty.', 'Path') }

    $separator = [IO.Path]::DirectorySeparatorChar
    $separators = [char[]]@($separator, [IO.Path]::AltDirectorySeparatorChar)
    $comparison = [StringComparison]::OrdinalIgnoreCase
    $basePath = [IO.Path]::GetFullPath($RelativeTo)
    $targetPath = [IO.Path]::GetFullPath($Path)
    $baseRoot = [IO.Path]::GetPathRoot($basePath)
    $targetRoot = [IO.Path]::GetPathRoot($targetPath)
    if (-not [string]::Equals($baseRoot, $targetRoot, $comparison)) { return $targetPath }

    $baseParts = @($basePath.Substring($baseRoot.Length).Split($separators, [StringSplitOptions]::RemoveEmptyEntries))
    $targetParts = @($targetPath.Substring($targetRoot.Length).Split($separators, [StringSplitOptions]::RemoveEmptyEntries))
    $common = 0
    $limit = [Math]::Min($baseParts.Count, $targetParts.Count)
    while ($common -lt $limit -and [string]::Equals([string]$baseParts[$common], [string]$targetParts[$common], $comparison)) { $common++ }

    $segments = New-Object 'System.Collections.Generic.List[string]'
    for ($i = $common; $i -lt $baseParts.Count; $i++) { [void]$segments.Add('..') }
    for ($i = $common; $i -lt $targetParts.Count; $i++) { [void]$segments.Add([string]$targetParts[$i]) }
    if ($segments.Count -eq 0) { return '.' }
    return [string]::Join([string]$separator, $segments.ToArray())
}

function Find-RepoFile {
    # Locate a repo file by ASCII wildcard so the script does not depend on how Windows
    # PowerShell 5.1 decodes non-ASCII literals in a UTF-8 file without BOM.
    param(
        [Parameter(Mandatory = $true)][string]$Directory,
        [Parameter(Mandatory = $true)][string]$Pattern
    )
    $found = @(Get-ChildItem -LiteralPath $Directory -File | Where-Object { $_.Name -like $Pattern })
    if ($found.Count -ne 1) { throw "Expected exactly one file matching $Pattern in $Directory, found $($found.Count)." }
    return $found[0]
}
$repo = Split-Path -Parent $PSScriptRoot
if (-not $Build) { $Build = Join-Path $repo 'build/windows-msvc-x64-release' }
$Build = (Resolve-Path -LiteralPath $Build).Path
$root = Join-Path (Split-Path -Parent $repo) 'bgxiong-00-release/dev-bgxiong-manduo'
$generations = Join-Path $root '.builds'
[IO.Directory]::CreateDirectory($generations) | Out-Null

$lock = [IO.File]::Open((Join-Path $root '.publish.lock'), 'OpenOrCreate', 'Write', 'None')
try {
    $register = Join-Path $repo 'scripts/register-mcp.ps1'
    $pointer = Join-Path $root 'current.txt'
    $connectManifest = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'BGXiong\Manduo\mcp-connect\mcp.json'
    if ((Test-Path -LiteralPath $register) -and (Test-Path -LiteralPath $pointer) -and (Test-Path -LiteralPath $connectManifest)) {
        $pointedGeneration = (Get-Content -LiteralPath $pointer -Encoding UTF8 | Select-Object -First 1).Trim()
        if ($pointedGeneration -cnotmatch '^[0-9a-f]{32}$') { throw "Invalid Manduo development pointer." }
        $pointedExe = Join-Path $root (Join-Path '.builds' (Join-Path $pointedGeneration 'manduo-mcp.exe'))
        if (Test-Path -LiteralPath $pointedExe) {
            $registered = $null
            try {
                $registered = [string]((Get-Content -LiteralPath $connectManifest -Raw -Encoding UTF8 | ConvertFrom-Json).mcpServers.'bgxiong-manduo'.command)
            } catch {
                $registered = $null
            }
            $pointedFull = (Get-Item -LiteralPath $pointedExe).FullName
            if ($registered -and ($registered -ne $pointedFull)) {
                Write-Output 'INCONSISTENT pointer and MCP registration. Checking the pointer payload before repair.'
                $pointerOk = $true
                try {
                    & $register -PackageRoot (Split-Path -Parent $pointedExe) -ProbeOnly | Out-Host
                } catch {
                    $pointerOk = $false
                    Write-Output ('Pointer payload is not a full rough-cut package. Registration left unchanged until the new candidate passes probe. ' + $_.Exception.Message)
                }
                if ($pointerOk) {
                    & $register -PackageRoot (Split-Path -Parent $pointedExe) | Out-Host
                }
            }
        }
    }
    $generation = [Guid]::NewGuid().ToString('N')
    $payload = (New-Item -ItemType Directory -Path (Join-Path $generations $generation)).FullName
    $cache = Get-Content -LiteralPath (Join-Path $Build 'CMakeCache.txt')
    if (-not $MediaPrefix) {
        $mlt = $cache | Where-Object { $_.StartsWith('MLT_LIBRARY:FILEPATH=') } | Select-Object -First 1
        if (-not $mlt) { throw 'Configure the Windows build with MLT enabled before publishing.' }
        $MediaPrefix = Split-Path -Parent (Split-Path -Parent $mlt.Split('=', 2)[1])
    }
    if (-not $MediaDependencyRoot) {
        $thirdParty = $cache | Where-Object { $_ -match '^MANDUO_THIRD_PARTY:[^=]+=' } | Select-Object -First 1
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
    $cmakeCmd = Get-Command cmake.exe -ErrorAction SilentlyContinue
    if ($cmakeCmd) {
        $cmake = $cmakeCmd.Source
    } else {
        $vsCmake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
        if (Test-Path -LiteralPath $vsCmake) {
            $cmake = $vsCmake
        } else {
            $cached = $cache | Where-Object { $_ -match '^CMAKE_COMMAND:[^=]+=' } | Select-Object -First 1
            if ($cached) { $cmake = $cached.Split('=', 2)[1].Trim() }
        }
    }
    if (-not $cmake -or -not (Test-Path -LiteralPath $cmake)) { throw 'cmake.exe is required.' }
    $buildCommand = 'call "{0}" && "{1}" --build "{2}" --target manduo-app manduo-cli manduo-mcp' -f $vcvars, $cmake, $Build
    & $env:ComSpec /d /c $buildCommand
    if ($LASTEXITCODE) { throw "Manduo build failed ($LASTEXITCODE)." }

    & (Join-Path $PSScriptRoot 'stage-windows-runtime.ps1') -Build $Build -MediaPrefix $MediaPrefix -MediaDependencyRoot $MediaDependencyRoot -Payload $payload
    if ((& git -C $repo rev-parse HEAD).Trim() -ne $commit) { throw 'Source revision changed during publication.' }

    $exe = Join-Path $payload 'manduo-app.exe'
    $required = @(Get-ChildItem -LiteralPath $payload -Recurse -File |
        Where-Object { $_.Extension -eq '.dll' -or $_.Name -in @('manduo-app.exe', 'manduo-cli.exe', 'manduo-mcp.exe', 'actions.json', 'motion-flow.json') } |
        ForEach-Object { (Get-RelativePath $payload $_.FullName).Replace('\', '/') })
    $receipt = [ordered]@{
        schemaVersion = 1
        programs = @{
            'manduo-app.exe' = (Get-FileHash -LiteralPath (Join-Path $payload 'manduo-app.exe')).Hash
            'manduo-cli.exe' = (Get-FileHash -LiteralPath (Join-Path $payload 'manduo-cli.exe')).Hash
            'manduo-mcp.exe' = (Get-FileHash -LiteralPath (Join-Path $payload 'manduo-mcp.exe')).Hash
        }
        sourceCommit = $commit
        sourceDirty = $dirty
        executableSha256 = (Get-FileHash -LiteralPath $exe).Hash.ToLowerInvariant()
        requiredFiles = $required
    }
    [IO.File]::WriteAllText((Join-Path $payload 'manduo.build.json'), ($receipt | ConvertTo-Json))
    $launcher = Find-RepoFile $repo 'bgxiong-manduo-*.cmd'
    Copy-Item -LiteralPath $launcher.FullName, (Join-Path $PSScriptRoot 'launch-dev.ps1'), (Join-Path $PSScriptRoot 'verify-payload.ps1') -Destination $root -Force

    $previousPointer = $null
    if (Test-Path -LiteralPath $pointer) {
        $previousPointer = [IO.File]::ReadAllText($pointer)
    }
    if (Test-Path -LiteralPath $register) {
        & $register -PackageRoot $payload -ProbeOnly | Out-Host
    }
    $temporary = Join-Path $root ('.current-' + $generation)
    [IO.File]::WriteAllText($temporary, $generation + [Environment]::NewLine)
    try {
        # .NET Framework (Windows PowerShell 5.1) has no File.Move(source, dest, overwrite).
        if ([IO.File]::Exists($pointer)) {
            [IO.File]::Replace($temporary, $pointer, [NullString]::Value)
        } else {
            [IO.File]::Move($temporary, $pointer)
        }
        if (Test-Path -LiteralPath $register) {
            & $register -PackageRoot $payload | Out-Host
        }
    } catch {
        if ($null -ne $previousPointer) {
            [IO.File]::WriteAllText($pointer, $previousPointer)
        } elseif (Test-Path -LiteralPath $pointer) {
            Remove-Item -LiteralPath $pointer -Force
        }
        throw
    }
    Write-Output "Published Manduo $commit ($($receipt.executableSha256)): $exe"
} finally {
    $lock.Dispose()
}
