[CmdletBinding()]
param(
    [string]$PackageRoot,
    [string]$Server,
    [string]$Guide,
    [switch]$CopyForAgent,
    [switch]$AllowDiscoveryOnly,
    [switch]$ProbeOnly,
    [int]$ProbeTimeoutSec = 20,
    [string]$FragmentPath,
    [string]$CursorConfig,
    [switch]$ApplyCursor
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

function Get-McpCapability([string]$exe, [int]$timeoutSec) {
    $probe = @'
import json, subprocess, sys
from pathlib import Path
exe = sys.argv[1]
timeout = float(sys.argv[2])
import os
command = [exe]
if exe.lower().endswith(".cmd") or exe.lower().endswith(".bat"):
    command = ["cmd.exe", "/d", "/c", exe]
flags = 0x08000000 if os.name == "nt" else 0
messages = [
  {"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"register-mcp","version":"1"}}},
  {"jsonrpc":"2.0","method":"notifications/initialized"},
  {"jsonrpc":"2.0","id":2,"method":"tools/list"},
]
inp = "\n".join(json.dumps(m, ensure_ascii=False) for m in messages) + "\n"
try:
    proc = subprocess.run(command, input=inp, capture_output=True, text=True, encoding="utf-8", timeout=timeout, cwd=str(Path(exe).parent), creationflags=flags)
except subprocess.TimeoutExpired as exc:
    print("TIMED_OUT 1")
    print("RC 124")
    print("COUNT 0")
    sys.exit(0)
print("TIMED_OUT 0")
print("RC", proc.returncode)
names = []
seen = set()
for line in proc.stdout.splitlines():
    try:
        obj = json.loads(line)
    except Exception:
        continue
    if obj.get("id") == 2 and "result" in obj:
        for tool in obj["result"].get("tools", []):
            name = tool.get("name")
            if name and name not in seen:
                seen.add(name)
                names.append(name)
print("COUNT", len(names))
for name in names:
    print("TOOL", name)
'@
    $temp = Join-Path ([IO.Path]::GetTempPath()) ('montaduo-mcp-probe-' + [guid]::NewGuid().ToString('N') + '.py')
    $timedOut = $false
    $returnCode = -1
    $names = @()
    try {
        [IO.File]::WriteAllText($temp, $probe, [Text.UTF8Encoding]::new($false))
        $output = & python $temp $exe $timeoutSec 2>&1 | Out-String
        foreach ($line in ($output -split "`r?`n")) {
            if ($line -eq 'TIMED_OUT 1') { $timedOut = $true }
            elseif ($line -match '^RC (-?\d+)$') { $returnCode = [int]$Matches[1] }
            elseif ($line -match '^TOOL (montaduo_[A-Za-z0-9_]+)$') { $names += $Matches[1] }
        }
    } finally {
        if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp -Force }
    }
    $unique = @($names | Select-Object -Unique)
    return [pscustomobject]@{
        Output = $output
        Names = $unique
        ReturnCode = $returnCode
        TimedOut = $timedOut
        Exited = ((-not $timedOut) -and $returnCode -ne 0)
    }
}

$baseEdit = @(
    'montaduo_create_project',
    'montaduo_open_project',
    'montaduo_import_asset',
    'montaduo_preview_edit',
    'montaduo_commit_edit',
    'montaduo_dump_sequence'
)
$roughCut = @(
    'montaduo_import_canvas',
    'montaduo_run_start',
    'montaduo_run_status',
    'montaduo_run_observe',
    'montaduo_run_stop',
    'montaduo_run_finish'
)

if (-not $Server) {
    if ($PackageRoot) {
        $payload = $PackageRoot
    } elseif (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'montaduo-mcp.exe')) {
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

$capability = Get-McpCapability $Server $ProbeTimeoutSec
$missingBase = @($baseEdit | Where-Object { $capability.Names -notcontains $_ })
$missingRough = @($roughCut | Where-Object { $capability.Names -notcontains $_ })
$profile = 'discovery'
if ($missingBase.Count -eq 0 -and $missingRough.Count -eq 0) { $profile = 'full-roughcut' }
elseif ($missingBase.Count -eq 0) { $profile = 'base-edit' }
$batch = Split-Path -Leaf $payload
$buildReceipt = Join-Path $payload 'montaduo.build.json'
$sourceCommit = $null
if (Test-Path -LiteralPath $buildReceipt) {
    try {
        $receipt = Get-Content -LiteralPath $buildReceipt -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($receipt.sourceCommit) { $sourceCommit = [string]$receipt.sourceCommit }
    } catch {
        $sourceCommit = $null
    }
}
$fullAcceptance = ($profile -eq 'full-roughcut' -and -not $capability.TimedOut -and -not $capability.Exited)
$probeKind = 'ok'
if ($capability.TimedOut) { $probeKind = 'timeout' }
elseif ($capability.Exited) { $probeKind = 'process_exit' }
elseif ($missingRough.Count -gt 0 -or $missingBase.Count -gt 0) { $probeKind = 'missing_names' }

$reregister = 'powershell -NoProfile -ExecutionPolicy Bypass -File "' + (Join-Path $PSScriptRoot 'register-mcp.ps1') + '" -PackageRoot "' + $payload + '"'
if (-not $fullAcceptance) {
    $lines = @(
        'MontaDuo MCP probe did not accept this binary as a full rough-cut package.',
        ('Probe: ' + $probeKind),
        ('Server: ' + $Server),
        ('Batch: ' + $batch),
        ('Profile: ' + $profile),
        ('ToolCount: ' + $capability.Names.Count),
        ('Tools: ' + ($capability.Names -join ', ')),
        ('MissingBase: ' + ($(if ($missingBase.Count) { $missingBase -join ', ' } else { '(none)' }))),
        ('MissingRoughCut: ' + ($(if ($missingRough.Count) { $missingRough -join ', ' } else { '(none)' }))),
        ('BaseEditComplete: ' + ($missingBase.Count -eq 0)),
        ('ReturnCode: ' + $capability.ReturnCode),
        ('ReRegister: ' + $reregister)
    )
    $message = $lines -join [Environment]::NewLine
    if ($ProbeOnly -or -not $AllowDiscoveryOnly) { throw $message }
    Write-Warning $message
}

$entry = [ordered]@{
    command = $Server
    args = @()
    cwd = $payload
}
$fragment = [ordered]@{
    mcpServers = [ordered]@{
        'bgxiong-montaduo' = $entry
    }
}
$fragmentJson = $fragment | ConvertTo-Json -Depth 6
if ($FragmentPath) {
    $fragmentDir = Split-Path -Parent $FragmentPath
    if ($fragmentDir) { [IO.Directory]::CreateDirectory($fragmentDir) | Out-Null }
    [IO.File]::WriteAllText($FragmentPath, $fragmentJson, [Text.UTF8Encoding]::new($false))
}

function Test-SameEntry($left, $right) {
    if ($null -eq $left -or $null -eq $right) { return $false }
    $la = @()
    $ra = @()
    if ($left.args) { $la = @($left.args) }
    if ($right.args) { $ra = @($right.args) }
    return ([string]$left.command -eq [string]$right.command -and [string]$left.cwd -eq [string]$right.cwd -and (($la -join '|') -eq ($ra -join '|')))
}

if ($CursorConfig) {
    if (-not (Test-Path -LiteralPath $CursorConfig)) {
        throw ('Cursor config does not exist: ' + $CursorConfig)
    }
    $originalBytes = [IO.File]::ReadAllBytes($CursorConfig)
    $originalText = [Text.Encoding]::UTF8.GetString($originalBytes)
    try {
        $doc = $originalText | ConvertFrom-Json
    } catch {
        Write-Output $fragmentJson
        throw ('Cursor config is not JSON. Original file was left unchanged: ' + $CursorConfig)
    }
    $props = @($doc.PSObject.Properties.Name)
    if ($props -notcontains 'mcpServers') {
        Write-Output $fragmentJson
        throw 'Cursor config has no mcpServers object. Original file was left unchanged.'
    }
    $current = $doc.mcpServers.'bgxiong-montaduo'
    if (Test-SameEntry $current $entry) {
        Write-Output 'CURSOR_UNCHANGED same entry'
    } elseif (-not $ApplyCursor) {
        $currentJson = if ($current) { $current | ConvertTo-Json -Depth 6 } else { '{}' }
        Write-Output 'CURSOR_DIFF'
        Write-Output 'CURRENT'
        Write-Output $currentJson
        Write-Output 'PROPOSED'
        Write-Output ($entry | ConvertTo-Json -Depth 6)
        throw 'Cursor entry differs. Re-run with -ApplyCursor to back up and replace that one entry.'
    } else {
        $again = [IO.File]::ReadAllBytes($CursorConfig)
        if ([Convert]::ToBase64String($again) -ne [Convert]::ToBase64String($originalBytes)) {
            throw 'Cursor config changed while it was being read. Original file was left unchanged.'
        }
        $backup = $CursorConfig + '.bak-' + [guid]::NewGuid().ToString('N')
        [IO.File]::Copy($CursorConfig, $backup, $false)
        $entryObject = [pscustomobject]@{
            command = $Server
            args = @()
            cwd = $payload
        }
        $doc.mcpServers | Add-Member -NotePropertyName 'bgxiong-montaduo' -NotePropertyValue $entryObject -Force
        $tempFile = $CursorConfig + '.tmp-' + [guid]::NewGuid().ToString('N')
        $merged = $doc | ConvertTo-Json -Depth 8
        [IO.File]::WriteAllText($tempFile, $merged, [Text.UTF8Encoding]::new($false))
        $third = [IO.File]::ReadAllBytes($CursorConfig)
        if ([Convert]::ToBase64String($third) -ne [Convert]::ToBase64String($originalBytes)) {
            Remove-Item -LiteralPath $tempFile -Force
            throw 'Cursor config changed before replace. Original file was left unchanged.'
        }
        [IO.File]::Copy($tempFile, $CursorConfig, $true)
        Remove-Item -LiteralPath $tempFile -Force
        Write-Output ('CURSOR_REPLACED backup=' + $backup)
    }
}

if ($ProbeOnly) {
    [pscustomobject]@{
        ProbeOnly = $true
        Server = $Server
        PackageRoot = $payload
        Batch = $batch
        SourceCommit = $sourceCommit
        Profile = $profile
        ToolCount = $capability.Names.Count
        Tools = $capability.Names
        FullAcceptance = [bool]$fullAcceptance
        Probe = $probeKind
        AllowDiscoveryOnly = [bool]$AllowDiscoveryOnly
    } | ConvertTo-Json -Depth 4
    return
}

$guideText = Get-Content -Raw -Encoding UTF8 -LiteralPath $Guide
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

$config = [ordered]@{
    mcpServers = [ordered]@{
        'bgxiong-montaduo' = $entry
    }
    montaduo = [ordered]@{
        packageRoot = $payload
        batch = $batch
        sourceCommit = $sourceCommit
        profile = $profile
        toolCount = $capability.Names.Count
        tools = $capability.Names
        registeredAt = (Get-Date).ToString('o')
        hasEditTools = ($missingBase.Count -eq 0)
        fullAcceptance = [bool]$fullAcceptance
        probe = $probeKind
    }
}
Write-ConnectionFile '接入说明.md' $guideText
Write-ConnectionFile 'mcp.json' ($config | ConvertTo-Json -Depth 6)
if ($CopyForAgent) {
    $handoffPath = Join-Path $payload 'mcp-handoff.txt'
    if (-not (Test-Path -LiteralPath $handoffPath)) {
        $handoffPath = Join-Path $PSScriptRoot 'mcp-handoff.txt'
    }
    if (Test-Path -LiteralPath $handoffPath) {
        Set-Clipboard -Value (Get-Content -Raw -Encoding UTF8 -LiteralPath $handoffPath)
    }
}
[pscustomobject]@{
    ConnectDir = $dir
    Server = $Server
    PackageRoot = $payload
    Batch = $batch
    Profile = $profile
    ToolCount = $capability.Names.Count
    FullAcceptance = [bool]$fullAcceptance
    Probe = $probeKind
    Tools = $capability.Names
} | ConvertTo-Json -Depth 4
