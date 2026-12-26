param(
    [Parameter(Mandatory)][string]$Installer,
    [Parameter(Mandatory)][string]$SigningKeyPath,
    [string]$OutputDirectory
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
& python (Join-Path $PSScriptRoot 'sync-distribution.py') --validate
if ($LASTEXITCODE) { throw 'Invalid Manduo distribution configuration.' }
$config = Get-Content -LiteralPath (Join-Path $repo 'contracts/manduo-distribution.json') -Raw -Encoding UTF8 | ConvertFrom-Json
if (!$OutputDirectory) { $OutputDirectory = Join-Path (Join-Path (Split-Path $repo -Parent) 'bgxiong-00-release') $config.stageDir }
$file = Get-Item -LiteralPath $Installer
$pattern = [regex]::Escape($config.installer).Replace([regex]::Escape('{version}'), '(\d+\.\d+\.\d+)')
if ($file.Name -cnotmatch ('^' + $pattern + '$')) {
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
$manifest = Join-Path $output $config.manifest
$payload = [ordered]@{
    schemaVersion = 1
    product = $config.product
    platform = $config.platform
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
    if ($config.signatureSuffix -cne '.sig') {
        Rename-Item -LiteralPath "$path.sig" -NewName ((Split-Path $path -Leaf) + $config.signatureSuffix)
    }
}
[IO.File]::WriteAllText((Join-Path $output $config.checksums), "$digest  $($file.Name)`n", [Text.UTF8Encoding]::new($false))
Get-ChildItem -LiteralPath $output -File | Select-Object Name, Length
