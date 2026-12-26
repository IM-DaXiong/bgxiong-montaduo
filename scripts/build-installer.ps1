param(
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$MediaPrefix,
    [Parameter(Mandatory)][string]$MediaDependencyRoot,
    [string]$OutputDirectory,
    [ValidatePattern('^[0-9]+\.[0-9]+\.[0-9]+$')][string]$Version = '0.1.6',
    [switch]$AllowDirtySource
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
& python (Join-Path $PSScriptRoot 'sync-distribution.py') --validate
if ($LASTEXITCODE) { throw 'Invalid Manduo distribution configuration.' }
$config = Get-Content -LiteralPath (Join-Path $repo 'contracts/manduo-distribution.json') -Raw -Encoding UTF8 | ConvertFrom-Json
if (!$OutputDirectory) { $OutputDirectory = Join-Path (Join-Path (Split-Path $repo -Parent) 'bgxiong-00-release') $config.releaseDir }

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

$repo = Split-Path -Parent $PSScriptRoot
$Build = (Resolve-Path -LiteralPath $Build).Path
$MediaPrefix = (Resolve-Path -LiteralPath $MediaPrefix).Path
$MediaDependencyRoot = (Resolve-Path -LiteralPath $MediaDependencyRoot).Path
$commit = (& git -C $repo rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0) { throw 'Cannot read Manduo source revision.' }
$changes = & git -C $repo status --porcelain
if ($LASTEXITCODE -ne 0) { throw 'Cannot read Manduo source status.' }
if ($changes -and -not $AllowDirtySource) { throw 'A release installer requires a clean Manduo checkout.' }
$compiler = (Get-Command makensis.exe -ErrorAction Stop).Source
$stage = (New-Item -ItemType Directory -Path (Join-Path $repo ('build/installer-' + [guid]::NewGuid()))).FullName
$payload = (New-Item -ItemType Directory -Path (Join-Path $stage 'payload')).FullName
$output = (New-Item -ItemType Directory -Force -Path $OutputDirectory).FullName
$installer = Join-Path $output ($config.installer.Replace('{version}', $Version))
if (Test-Path -LiteralPath $installer) { throw "Choose an empty installer output: $installer" }

& (Join-Path $PSScriptRoot 'stage-windows-runtime.ps1') -Build $Build -MediaPrefix $MediaPrefix -MediaDependencyRoot $MediaDependencyRoot -Payload $payload

Copy-Item -LiteralPath (Join-Path $repo 'prototype/mcp-handoff.txt'), (Join-Path $PSScriptRoot 'register-mcp.ps1') -Destination $payload
# Resolve by ASCII wildcard: Windows PowerShell 5.1 misreads non-ASCII literals in this UTF-8 file without BOM.
$agentCmd = @(Get-ChildItem -LiteralPath $PSScriptRoot -File -Filter '*.cmd')
if ($agentCmd.Count -ne 1) { throw "Expected exactly one .cmd file in $PSScriptRoot, found $($agentCmd.Count)." }
Copy-Item -LiteralPath $agentCmd[0].FullName -Destination $payload
foreach ($file in @('PACKAGE.txt','package-self-test.out.txt','package-self-test.err.txt','manduo-domain-test.exe','manduo-media-bench.exe')) {
    $path = Join-Path $payload $file
    if (Test-Path -LiteralPath $path) { Move-Item -LiteralPath $path -Destination $stage }
}

$licenseRoot = (New-Item -ItemType Directory -Path (Join-Path $payload 'licenses')).FullName
Get-ChildItem -LiteralPath (Join-Path $MediaDependencyRoot 'share') -Directory | ForEach-Object {
    $notice = Join-Path $_.FullName 'copyright'
    if (Test-Path -LiteralPath $notice) { Copy-Item -LiteralPath $notice -Destination (Join-Path $licenseRoot ($_.Name + '.txt')) }
}
$requiredFiles = @(
    Get-ChildItem -LiteralPath $payload -Recurse -File |
        Where-Object { $_.Extension -eq '.dll' -or $_.Name -in @('manduo-app.exe', 'manduo-cli.exe', 'manduo-mcp.exe', 'actions.json') } |
        ForEach-Object { (Get-RelativePath $payload $_.FullName).Replace('\', '/') }
)
$receipt = @{
    programs = @{
            'manduo-app.exe' = (Get-FileHash -LiteralPath (Join-Path $payload 'manduo-app.exe')).Hash
            'manduo-cli.exe' = (Get-FileHash -LiteralPath (Join-Path $payload 'manduo-cli.exe')).Hash
            'manduo-mcp.exe' = (Get-FileHash -LiteralPath (Join-Path $payload 'manduo-mcp.exe')).Hash
        }
    sourceCommit = $commit
    schemaVersion = 1
    sourceDirty = [bool]$changes
    version = $Version
    requiredFiles = $requiredFiles
    executableSha256 = (Get-FileHash -LiteralPath (Join-Path $payload 'manduo-app.exe') -Algorithm SHA256).Hash.ToLowerInvariant()
}
[IO.File]::WriteAllText((Join-Path $payload 'manduo.build.json'), ($receipt | ConvertTo-Json), [Text.UTF8Encoding]::new($false))

$removeScript = Join-Path $stage 'remove-files.nsh'
$removeLines = foreach ($entry in (Get-ChildItem -LiteralPath $payload -Recurse -File)) {
    $relative = (Get-RelativePath $payload $entry.FullName).Replace('$', '$$')
    'Delete "$INSTDIR\' + $relative + '"'
}
$removeLines += foreach ($entry in (Get-ChildItem -LiteralPath $payload -Recurse -Directory | Sort-Object { $_.FullName.Length } -Descending)) {
    $relative = (Get-RelativePath $payload $entry.FullName).Replace('$', '$$')
    'RMDir "$INSTDIR\' + $relative + '"'
}
# -Encoding utf8BOM exists only in PowerShell 6+; write UTF-8 with BOM explicitly for Windows PowerShell 5.1.
$removeText = (@($removeLines) | ForEach-Object { [string]$_ + [Environment]::NewLine }) -join ''
[IO.File]::WriteAllText($removeScript, $removeText, [Text.UTF8Encoding]::new($true))
& $compiler /V2 "/DPRODUCT_VERSION=$Version" "/DPAYLOAD=$payload" "/DUNINSTALL_FILES=$removeScript" "/DINSTALLER_OUTPUT=$installer" (Join-Path $PSScriptRoot 'windows/manduo.nsi')
if ($LASTEXITCODE -ne 0) { throw "Manduo installer compilation failed with exit $LASTEXITCODE" }
Get-Item -LiteralPath $installer
