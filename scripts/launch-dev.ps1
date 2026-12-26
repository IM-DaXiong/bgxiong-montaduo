$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
if ((Split-Path $root -Leaf) -eq 'scripts') {
    $root = Join-Path (Split-Path (Split-Path $root -Parent) -Parent) 'bgxiong-00-release\dev-bgxiong-manduo'
}
$generation = [IO.File]::ReadAllText((Join-Path $root 'current.txt')).Trim()
if ($generation -cnotmatch '^[0-9a-f]{32}$') { throw 'Invalid Manduo development pointer.' }
$payload = Join-Path $root ".builds\$generation"
. (Join-Path $PSScriptRoot 'verify-payload.ps1')
$receipt = Test-ManduoPayload $payload
$exe = Join-Path $payload 'manduo-app.exe'
if ($args[0] -eq '--probe') {
    [ordered]@{ executable = $exe; sourceCommit = $receipt.sourceCommit; sha256 = $receipt.executableSha256; generation = $generation } | ConvertTo-Json -Compress
} elseif ($args.Count) {
    & $exe @args | Out-Host
    exit $LASTEXITCODE
} else {
    Start-Process -FilePath $exe -WorkingDirectory $payload -WindowStyle Normal
}
