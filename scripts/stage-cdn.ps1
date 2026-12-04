param(
    [Parameter(Mandatory)][string]$Installer,
    [Parameter(Mandatory)][string]$SigningKeyPath,
    [Parameter(Mandatory)][string]$OutputDirectory
)
$ErrorActionPreference = 'Stop'
$file = Get-Item -LiteralPath $Installer
if ($file.Name -notmatch '^bgxiong-montaduo_(\d+\.\d+\.\d+)_x64-setup\.exe$') {
    throw 'The installer filename does not match the release contract.'
}
$version = $Matches[1]
$key = (Resolve-Path -LiteralPath $SigningKeyPath).Path
$output = (New-Item -ItemType Directory -Force -Path $OutputDirectory).FullName
if (@(Get-ChildItem -LiteralPath $output -Force).Count) { throw 'Select an empty CDN staging directory.' }
$installerPath = Join-Path $output $file.Name
Copy-Item -LiteralPath $file.FullName -Destination $installerPath
$digest = (Get-FileHash -LiteralPath $installerPath -Algorithm SHA256).Hash.ToLowerInvariant()
if ($digest -ne (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()) {
    throw 'Staged installer SHA-256 differs from the release installer.'
}
$manifest = Join-Path $output 'latest.json'
$payload = [ordered]@{
    schemaVersion = 1
    product = 'bgxiong-montaduo'
    platform = 'windows-x64'
    version = $version
    bytes = $file.Length
    sha256 = $digest
}
[IO.File]::WriteAllText($manifest, ($payload | ConvertTo-Json), [Text.UTF8Encoding]::new($false))
foreach ($path in @($installerPath, $manifest)) {
    & cargo tauri signer sign --private-key-path $key $path | Out-Null
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath "$path.sig" -PathType Leaf)) {
        throw "Failed to sign $(Split-Path -Leaf $path)"
    }
}
[IO.File]::WriteAllText((Join-Path $output 'SHA256SUMS.txt'), "$digest  $($file.Name)`n", [Text.UTF8Encoding]::new($false))
Get-ChildItem -LiteralPath $output -File | Select-Object Name, Length
