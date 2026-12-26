[CmdletBinding()]
param(
    [string]$PackageRoot,
    [string]$Server,
    [string]$Guide,
    [switch]$CopyForAgent,
    [switch]$AllowDiscoveryOnly,
    [switch]$ProbeOnly,
    [switch]$Unregister,
    [int]$ProbeTimeoutSec = 20,
    [string]$FragmentPath,
    [string]$CursorConfig,
    [switch]$ApplyCursor
)
$ErrorActionPreference = 'Stop'

if ($Unregister) {
    $connection = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'BGXiong\Manduo\mcp-connect'
    $manifest = Join-Path $connection 'mcp.json'
    if (Test-Path -LiteralPath $manifest -PathType Leaf) {
        $registered = (Get-Content -LiteralPath $manifest -Raw -Encoding UTF8 | ConvertFrom-Json).mcpServers.'bgxiong-manduo'.command
        if ($registered -eq (Join-Path $PackageRoot 'manduo-mcp.exe')) {
            Remove-Item -LiteralPath $manifest -Force
            $guideFile = Join-Path $connection '接入说明.md'
            if (Test-Path -LiteralPath $guideFile) { Remove-Item -LiteralPath $guideFile -Force }
        }
    }
    return
}

function Resolve-DevelopmentRoot {
    $here = $PSScriptRoot
    $candidates = @(
        (Join-Path (Split-Path -Parent (Split-Path -Parent $here)) 'bgxiong-00-release\dev-bgxiong-manduo'),
        (Join-Path (Split-Path -Parent $here) '..\bgxiong-00-release\dev-bgxiong-manduo')
    )
    foreach ($candidate in $candidates) {
        try {
            $full = [IO.Path]::GetFullPath($candidate)
        } catch {
            continue
        }
        if (Test-Path -LiteralPath (Join-Path $full 'current.txt')) { return $full }
    }
    return $null
}

function Resolve-CurrentPayload([string]$root) {
    $pointer = Join-Path $root 'current.txt'
    if (-not (Test-Path -LiteralPath $pointer)) { return $null }
    $generation = (Get-Content -LiteralPath $pointer -Encoding UTF8 | Select-Object -First 1).Trim()
    if ($generation -cnotmatch '^[0-9a-f]{32}$') { return $null }
    $payload = Join-Path $root (Join-Path '.builds' $generation)
    if (Test-Path -LiteralPath (Join-Path $payload 'manduo-mcp.exe')) { return $payload }
    return $null
}

function Get-McpCapability([string]$exe, [int]$timeoutSec) {
    $proc = New-Object Diagnostics.Process
    $info = $proc.StartInfo
    $info.FileName = $exe
    if ($exe -match '\.(cmd|bat)$') {
        $info.FileName = $env:ComSpec
        $info.Arguments = '/d /c ""' + $exe + '""'
    }
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = [Text.Encoding]::UTF8
    $names = @()
    try {
        [void]$proc.Start()
        $read = $proc.StandardOutput.ReadToEndAsync()
        $err = $proc.StandardError.ReadToEndAsync()
        $proc.StandardInput.WriteLine('{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"register-mcp","version":"1"}}}')
        $proc.StandardInput.WriteLine('{"jsonrpc":"2.0","method":"notifications/initialized"}')
        $proc.StandardInput.WriteLine('{"jsonrpc":"2.0","id":2,"method":"tools/list"}')
        $proc.StandardInput.Close()
        $timedOut = !$proc.WaitForExit(1000 * $timeoutSec)
        if ($timedOut) { $proc.Kill(); $returnCode = 124; $output = '' }
        else {
            $returnCode = $proc.ExitCode
            $output = $read.Result
            foreach ($line in ($output -split "\r?\n")) {
                if (!$line.Trim()) { continue }
                $response = $line | ConvertFrom-Json
                if ($response.id -eq 2) {
                    $names = @($response.result.tools | ForEach-Object { $_.name } | Where-Object { $_ -cmatch '^manduo_[a-zA-Z0-9_]+$' })
                }
            }
        }
    } finally { $proc.Dispose() }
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
    'manduo_create_project',
    'manduo_open_project',
    'manduo_import_asset',
    'manduo_preview_edit',
    'manduo_commit_edit',
    'manduo_dump_sequence'
)
$roughCut = @(
    'manduo_import_canvas',
    'manduo_run_start',
    'manduo_run_status',
    'manduo_run_observe',
    'manduo_run_stop',
    'manduo_run_finish'
)

if (-not $Server) {
    if ($PackageRoot) {
        $payload = $PackageRoot
    } elseif (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'manduo-mcp.exe')) {
        $payload = $PSScriptRoot
    } else {
        $devRoot = Resolve-DevelopmentRoot
        if ($devRoot) {
            $payload = Resolve-CurrentPayload $devRoot
        } else {
            throw 'Cannot locate Manduo package. Pass -PackageRoot or -Server, or publish the development package first.'
        }
    }
    if (-not $payload) {
        throw 'current.txt does not point at a payload that contains manduo-mcp.exe.'
    }
    . (Join-Path $PSScriptRoot 'verify-payload.ps1')
    $null = Test-ManduoPayload $payload
    $candidate = Join-Path $payload 'manduo-mcp.exe'
    if (-not (Test-Path -LiteralPath $candidate)) {
        throw ("Complete Manduo package is missing manduo-mcp.exe: " + $payload)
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
$buildReceipt = Join-Path $payload 'manduo.build.json'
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
        'Manduo MCP probe did not accept this binary as a full rough-cut package.',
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
        'bgxiong-manduo' = $entry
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
    $current = $doc.mcpServers.'bgxiong-manduo'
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
        $doc.mcpServers | Add-Member -NotePropertyName 'bgxiong-manduo' -NotePropertyValue $entryObject -Force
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
$dir = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'BGXiong\Manduo\mcp-connect'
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
        'bgxiong-manduo' = $entry
    }
    manduo = [ordered]@{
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
