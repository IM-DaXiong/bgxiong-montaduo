param(
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$MediaPrefix,
    [Parameter(Mandatory)][string]$MediaDependencyRoot,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidatePattern('^[0-9]+\.[0-9]+\.[0-9]+$')][string]$Version = '0.1.1',
    [switch]$AllowDirtySource
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$Build = (Resolve-Path -LiteralPath $Build).Path
$MediaPrefix = (Resolve-Path -LiteralPath $MediaPrefix).Path
$MediaDependencyRoot = (Resolve-Path -LiteralPath $MediaDependencyRoot).Path
$commit = (& git -C $repo rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0) { throw 'Cannot read MontaDuo source revision.' }
$changes = & git -C $repo status --porcelain
if ($LASTEXITCODE -ne 0) { throw 'Cannot read MontaDuo source status.' }
if ($changes -and -not $AllowDirtySource) { throw 'A release installer requires a clean MontaDuo checkout.' }
$compiler = (Get-Command makensis.exe -ErrorAction Stop).Source
$stage = (New-Item -ItemType Directory -Path (Join-Path $repo ('build/installer-' + [guid]::NewGuid()))).FullName
$payload = (New-Item -ItemType Directory -Path (Join-Path $stage 'payload')).FullName
$output = (New-Item -ItemType Directory -Force -Path $OutputDirectory).FullName
$installer = Join-Path $output "bgxiong-montaduo_${Version}_x64-setup.exe"
if (Test-Path -LiteralPath $installer) { throw "Choose an empty installer output: $installer" }

& (Join-Path $PSScriptRoot 'stage-windows-runtime.ps1') -Build $Build -MediaPrefix $MediaPrefix -MediaDependencyRoot $MediaDependencyRoot -Payload $payload

Copy-Item -LiteralPath (Join-Path $repo 'prototype/mcp-handoff.txt'), (Join-Path $PSScriptRoot 'register-mcp.ps1') -Destination $payload
Copy-Item -LiteralPath (Join-Path $PSScriptRoot '复制给智能体.cmd') -Destination $payload
foreach ($file in @('PACKAGE.txt','package-self-test.out.txt','package-self-test.err.txt','montaduo-domain-test.exe','montaduo-media-bench.exe')) {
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
        Where-Object { $_.Extension -eq '.dll' -or $_.Name -in @('montaduo-app.exe', 'actions.json') } |
        ForEach-Object { [IO.Path]::GetRelativePath($payload, $_.FullName).Replace('\', '/') }
)
$receipt = @{
    sourceCommit = $commit
    sourceDirty = [bool]$changes
    version = $Version
    requiredFiles = $requiredFiles
    executableSha256 = (Get-FileHash -LiteralPath (Join-Path $payload 'montaduo-app.exe') -Algorithm SHA256).Hash.ToLowerInvariant()
}
[IO.File]::WriteAllText((Join-Path $payload 'montaduo.build.json'), ($receipt | ConvertTo-Json), [Text.UTF8Encoding]::new($false))

$removeScript = Join-Path $stage 'remove-files.nsh'
$removeLines = foreach ($entry in (Get-ChildItem -LiteralPath $payload -Recurse -File)) {
    $relative = [IO.Path]::GetRelativePath($payload, $entry.FullName).Replace('$', '$$')
    'Delete "$INSTDIR\' + $relative + '"'
}
$removeLines += foreach ($entry in (Get-ChildItem -LiteralPath $payload -Recurse -Directory | Sort-Object { $_.FullName.Length } -Descending)) {
    $relative = [IO.Path]::GetRelativePath($payload, $entry.FullName).Replace('$', '$$')
    'RMDir "$INSTDIR\' + $relative + '"'
}
Set-Content -LiteralPath $removeScript -Value $removeLines -Encoding utf8BOM
& $compiler /V2 "/DPRODUCT_VERSION=$Version" "/DPAYLOAD=$payload" "/DUNINSTALL_FILES=$removeScript" "/DINSTALLER_OUTPUT=$installer" (Join-Path $PSScriptRoot 'windows/montaduo.nsi')
if ($LASTEXITCODE -ne 0) { throw "MontaDuo installer compilation failed with exit $LASTEXITCODE" }
Get-Item -LiteralPath $installer
