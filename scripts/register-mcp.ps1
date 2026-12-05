[CmdletBinding()]
param(
    [string]$PackageRoot,
    [string]$Server,
    [string]$Guide,
    [switch]$CopyForAgent,
    [switch]$AllowDiscoveryOnly
)
$ErrorActionPreference = 'Stop'

function Resolve-DevelopmentRoot {
    $here = $PSScriptRoot
    $candidates = @(
        (Join-Path (Split-Path -Parent (Split-Path -Parent $here)) 'bgxiong-00-release\dev-bgxiong-montaduo'),
        (Join-Path (Split-Path -Parent $here) '..\bgxiong-00-release\dev-bgxiong-montaduo')
    )
    foreach ($candidate in $candidates) {
        try {
            $full = [IO.Path]::GetFullPath($candidate)
        } catch {
            continue
        }
        if (Test-Path -LiteralPath (Join-Path $full 'current.txt')) { return $full }
    }
    $installed = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'BGXiong\MontaDuo'
    if (Test-Path -LiteralPath (Join-Path $installed 'current.txt')) { return $installed }
    return $null
}

function Resolve-CurrentPayload([string]$root) {
    $pointer = Join-Path $root 'current.txt'
    if (-not (Test-Path -LiteralPath $pointer)) { return $null }
    $generation = (Get-Content -LiteralPath $pointer -Encoding UTF8 | Select-Object -First 1).Trim()
    if (-not $generation) { return $null }
    $payload = Join-Path $root (Join-Path '.builds' $generation)
    if (Test-Path -LiteralPath (Join-Path $payload 'montaduo-mcp.exe')) { return $payload }
    if (Test-Path -LiteralPath (Join-Path $root 'montaduo-mcp.exe')) { return $root }
    return $null
}

function Get-McpCapability([string]$exe) {
    $probe = @'
import json, subprocess, sys
from pathlib import Path
exe = sys.argv[1]
messages = [
  {"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"register-mcp","version":"1"}}},
  {"jsonrpc":"2.0","method":"notifications/initialized"},
  {"jsonrpc":"2.0","id":2,"method":"tools/list"},
]
inp = "\n".join(json.dumps(m, ensure_ascii=False) for m in messages) + "\n"
proc = subprocess.run([exe], input=inp, capture_output=True, text=True, encoding="utf-8", timeout=20, cwd=str(Path(exe).parent))
names = []
for line in proc.stdout.splitlines():
    try:
        obj = json.loads(line)
    except Exception:
        continue
    if obj.get("id") == 2 and "result" in obj:
        names = [t["name"] for t in obj["result"].get("tools", [])]
print("RC", proc.returncode)
print("COUNT", len(names))
for name in names:
    print(name)
'@
    $temp = Join-Path ([IO.Path]::GetTempPath()) ('montaduo-mcp-probe-' + [guid]::NewGuid().ToString('N') + '.py')
    try {
        [IO.File]::WriteAllText($temp, $probe, [Text.UTF8Encoding]::new($false))
        $output = & python $temp $exe 2>&1 | Out-String
        $names = @()
        foreach ($line in ($output -split "`r?`n")) {
            if ($line -match '^(montaduo_[A-Za-z0-9_]+)$') { $names += $Matches[1] }
        }
        return [pscustomobject]@{
            Output = $output
            Names = $names
            HasEdit = ($names -contains 'montaduo_create_project' -and $names -contains 'montaduo_commit_edit' -and $names -contains 'montaduo_import_asset' -and $names -contains 'montaduo_preview_edit' -and $names -contains 'montaduo_dump_sequence' -and $names -contains 'montaduo_open_project')
        }
    } finally {
        if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp -Force }
    }
}

$requiredEdit = @(
    'montaduo_create_project',
    'montaduo_open_project',
    'montaduo_import_asset',
    'montaduo_preview_edit',
    'montaduo_commit_edit',
    'montaduo_dump_sequence'
)

if (-not $Server) {
    if ($PackageRoot) {
        $payload = $PackageRoot
    } elseif (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'montaduo-mcp.exe')) {
        # Installer/dev payload copies register-mcp.ps1 beside montaduo-mcp.exe; prefer that batch.
        $payload = $PSScriptRoot
    } else {
        $devRoot = Resolve-DevelopmentRoot
        if ($devRoot) {
            $payload = Resolve-CurrentPayload $devRoot
        } else {
            throw 'Cannot locate MontaDuo package. Pass -PackageRoot or -Server, or publish the development package first.'
        }
    }
    if (-not $payload) {
        throw 'current.txt does not point at a payload that contains montaduo-mcp.exe.'
    }
    $candidate = Join-Path $payload 'montaduo-mcp.exe'
    if (-not (Test-Path -LiteralPath $candidate)) {
        throw ("Complete MontaDuo package is missing montaduo-mcp.exe: " + $payload)
    }
    $Server = (Get-Item -LiteralPath $candidate).FullName
} else {
    $Server = (Get-Item -LiteralPath $Server).FullName
    $payload = Split-Path -Parent $Server
}

if (-not $Guide) {
    $guideDirs = @($payload, $PSScriptRoot, (Join-Path (Split-Path -Parent $PSScriptRoot) 'src\agent'))
    foreach ($guideDir in $guideDirs) {
        if (-not $guideDir -or -not (Test-Path -LiteralPath $guideDir)) { continue }
        $hit = Get-ChildItem -LiteralPath $guideDir -Filter '*.md' -File -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -like '*connect*' -or $_.Name -like '*guide*' -or $_.Name -like '*说明*' -or $_.Name -eq 'README.md' } |
            Select-Object -First 1
        if (-not $hit) {
            $hit = Get-ChildItem -LiteralPath $guideDir -Filter '*.md' -File -ErrorAction SilentlyContinue |
                Where-Object { $_.Length -gt 200 -and $_.Length -lt 20000 } |
                Select-Object -First 1
        }
        if ($hit) { $Guide = $hit.FullName; break }
    }
}
if (-not $Guide -or -not (Test-Path -LiteralPath $Guide)) {
    throw 'Guide markdown not found beside the package or repository.'
}

$capability = Get-McpCapability $Server
$missing = @($requiredEdit | Where-Object { $capability.Names -notcontains $_ })
if ($missing.Count -gt 0) {
    $message = @(
        'Registered MCP binary only exposes discovery or incomplete edit tools.',
        ("Server: " + $Server),
        ("Tools: " + ($capability.Names -join ', ')),
        ("Missing: " + ($missing -join ', ')),
        'Publish/package the current development batch and re-run register-mcp.ps1 against that payload.'
    ) -join [Environment]::NewLine
    if (-not $AllowDiscoveryOnly) { throw $message }
    Write-Warning $message
}

$guideText = Get-Content -Raw -Encoding UTF8 -LiteralPath $Guide
$handoffPath = Join-Path $payload 'mcp-handoff.txt'
if (-not (Test-Path -LiteralPath $handoffPath)) {
    $handoffPath = Join-Path $PSScriptRoot 'mcp-handoff.txt'
}
$dir = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'BGXiong\MontaDuo\mcp-connect'
[IO.Directory]::CreateDirectory($dir) | Out-Null

function Write-ConnectionFile([string]$name, [string]$content) {
    $path = Join-Path $dir $name
    $tempFile = Join-Path $dir ([Guid]::NewGuid().ToString('N') + '.tmp')
    try {
        [IO.File]::WriteAllText($tempFile, $content, [Text.UTF8Encoding]::new($false))
        if ([IO.File]::Exists($path)) { [IO.File]::Replace($tempFile, $path, $tempFile + '.previous') }
        else { [IO.File]::Move($tempFile, $path) }
    } finally {
        foreach ($leftover in @($tempFile, ($tempFile + '.previous'))) {
            if ([IO.File]::Exists($leftover)) { [IO.File]::Delete($leftover) }
        }
    }
}

$config = @{
    mcpServers = @{
        'bgxiong-montaduo' = @{
            command = $Server
            args = @()
            cwd = $payload
        }
    }
    montaduo = @{
        packageRoot = $payload
        toolCount = $capability.Names.Count
        tools = $capability.Names
        registeredAt = (Get-Date).ToString('o')
        hasEditTools = [bool]$capability.HasEdit
    }
}
Write-ConnectionFile '接入说明.md' $guideText
Write-ConnectionFile 'mcp.json' ($config | ConvertTo-Json -Depth 6)
if ($CopyForAgent -and (Test-Path -LiteralPath $handoffPath)) {
    Set-Clipboard -Value (Get-Content -Raw -Encoding UTF8 -LiteralPath $handoffPath)
}
[pscustomobject]@{
    ConnectDir = $dir
    Server = $Server
    PackageRoot = $payload
    ToolCount = $capability.Names.Count
    HasEditTools = [bool]$capability.HasEdit
    Tools = $capability.Names
} | ConvertTo-Json -Depth 4
