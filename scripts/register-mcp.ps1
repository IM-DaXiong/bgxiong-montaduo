[CmdletBinding()]
param([switch]$CopyForAgent)
$ErrorActionPreference = 'Stop'
$server = (Get-Item -LiteralPath (Join-Path $PSScriptRoot 'montaduo-mcp.exe')).FullName
$guide = Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $PSScriptRoot '接入说明.md')
$handoff = Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $PSScriptRoot 'mcp-handoff.txt')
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
$config = @{mcpServers = @{'bgxiong-montaduo' = @{command = $server; args = @()}}}
Write-ConnectionFile '接入说明.md' $guide
Write-ConnectionFile 'mcp.json' ($config | ConvertTo-Json -Depth 4)
if ($CopyForAgent) { Set-Clipboard -Value $handoff }
Write-Output $dir
