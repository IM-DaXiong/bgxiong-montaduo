param([Parameter(Mandatory)][string]$Stage)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$stageRoot = (Resolve-Path -LiteralPath $Stage).Path
if (!(Split-Path $stageRoot -Leaf).StartsWith('installer-') -or
    (Split-Path $stageRoot -Parent) -ne (Join-Path $repo 'build')) { throw 'Expected a build-installer staging directory' }
$id = [guid]::NewGuid().ToString('N')
$root = (New-Item -ItemType Directory -Path (Join-Path $repo "build\test-$id")).FullName
$target = Join-Path $root 'Programs\BGXiong\Manduo'
$key = "Software\BGXiongManduoTest-$id"
$registry = "HKCU:\$key"
$payload = Join-Path $root 'payload'
Copy-Item -LiteralPath (Join-Path $stageRoot 'payload') -Destination $payload -Recurse
$register = Join-Path $payload 'register-mcp.ps1'
$content = [IO.File]::ReadAllText($register).Replace("[Environment]::GetFolderPath('LocalApplicationData')", "'$root'")
if ($content.Contains('LocalApplicationData') -or !$content.Contains($root)) { throw 'MCP isolation failed' }
[IO.File]::WriteAllText($register,$content,[Text.UTF8Encoding]::new($true))
$source = [IO.File]::ReadAllText((Join-Path $repo 'scripts/windows/manduo.nsi'))
$source = $source.Replace('$LOCALAPPDATA',$root).Replace('$SMPROGRAMS',"$root\Menu").Replace(
    'Software\Microsoft\Windows\CurrentVersion\Uninstall\BGXiongManduo',$key).Replace(
    '${__FILEDIR__}\..\..\assets\brand\manduo.ico',"$repo\assets\brand\manduo.ico")
if ($source -match 'LOCALAPPDATA|SMPROGRAMS|CurrentVersion' -or !$source.Contains($key) -or !$source.Contains($target)) { throw 'NSIS isolation failed' }
$nsi = Join-Path $root 'isolated.nsi'
[IO.File]::WriteAllText($nsi,$source,[Text.UTF8Encoding]::new($true))
$setup = Join-Path $root 'manduo-isolated-setup.exe'
$remove = Join-Path $stageRoot 'remove-files.nsh'
$receipt = Join-Path $payload 'manduo.build.json'
$r = [IO.File]::ReadAllText($receipt) | ConvertFrom-Json
function Build-IsolatedSetup([string]$Version) {
    $r.version = $Version
    [IO.File]::WriteAllText($receipt,($r | ConvertTo-Json -Depth 5),[Text.UTF8Encoding]::new($false))
    & makensis.exe /V2 "/DPRODUCT_VERSION=$Version" "/DPAYLOAD=$payload" "/DUNINSTALL_FILES=$remove" "/DINSTALLER_OUTPUT=$setup" $nsi
    if ($LASTEXITCODE) { throw "NSIS build failed $LASTEXITCODE" }
}
function Invoke-IsolatedSetup([string]$Path,[bool]$Success) {
    $p = Start-Process -FilePath $Path -ArgumentList '/S' -PassThru -WindowStyle Hidden
    if (!$p.WaitForExit(120000)) { throw "Timeout $Path" }
    if (($p.ExitCode -eq 0) -ne $Success) { throw "Unexpected status $($p.ExitCode) at $Path" }
}
function Assert-IsolatedInstallation([string]$Version) {
    $data = Get-ItemProperty -LiteralPath $registry
    if ($data.InstallLocation -ne $target -or $data.DisplayVersion -ne $Version) { throw 'Registration mismatch' }
    . (Join-Path $repo 'scripts/verify-payload.ps1')
    if ((Test-ManduoPayload $target).version -ne $Version) { throw 'Version mismatch' }
    $mcp = Get-Content -LiteralPath "$root\BGXiong\Manduo\mcp-connect\mcp.json" -Raw | ConvertFrom-Json
    if ($mcp.mcpServers.'bgxiong-manduo'.command -ne "$target\manduo-mcp.exe" -or !$mcp.manduo.fullAcceptance) { throw 'Wrong MCP target' }
    if (!(Test-Path -LiteralPath "$root\Menu\BGXiong\Manduo.lnk")) { throw 'Missing shortcut' }
    $app = Start-Process -FilePath "$target\manduo-app.exe" -ArgumentList '--self-test-launch' -WindowStyle Hidden -Wait -PassThru
    if ($app.ExitCode) { throw 'Installed app failed to launch' }
    Write-Output "PASS Manduo $Version silent installation, receipt, shortcut, MCP and launch"
}
Write-Output "Test root $root"
Build-IsolatedSetup '0.1.5'
[void](New-Item -ItemType Directory -Path $target)
[IO.File]::WriteAllText("$target\foreign.txt",'untouched')
Invoke-IsolatedSetup $setup $false
if ((Test-Path $registry) -or (Get-Content "$target\foreign.txt") -ne 'untouched') { throw 'Foreign directory changed' }
Rename-Item -LiteralPath $target -NewName 'OldEditor'
Write-Output 'PASS foreign directory rejected'
Invoke-IsolatedSetup $setup $true
Assert-IsolatedInstallation '0.1.5'
[IO.File]::WriteAllText("$target\unowned.txt",'keep')
Build-IsolatedSetup '0.1.6'
Invoke-IsolatedSetup $setup $true
Assert-IsolatedInstallation '0.1.6'
Invoke-IsolatedSetup "$target\uninstall.exe" $true
for ($i=0; $i -lt 200 -and (Test-Path "$target\manduo-app.exe"); $i++) { Start-Sleep -Milliseconds 100 }
foreach ($item in @($registry,"$target\manduo-app.exe","$root\Menu\BGXiong\Manduo.lnk","$root\BGXiong\Manduo\mcp-connect\mcp.json")) {
    if (Test-Path -LiteralPath $item) { throw "Not uninstalled: $item" }
}
if ((Get-Content "$target\unowned.txt") -ne 'keep' -or (Get-Content "$root\Programs\BGXiong\OldEditor\foreign.txt") -ne 'untouched') { throw 'Unowned data changed' }
Write-Output 'PASS uninstall kept unrelated files and sibling installation'
