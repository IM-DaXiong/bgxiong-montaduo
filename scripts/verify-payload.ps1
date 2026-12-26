function Test-ManduoPayload([string]$Payload) {
    $r = [IO.File]::ReadAllText((Join-Path $Payload 'manduo.build.json')) | ConvertFrom-Json
    if ($r.sourceCommit -cnotmatch '^[a-f0-9]{40}$' -or !$r.requiredFiles -or !$r.executableSha256) { throw 'Invalid Manduo build receipt.' }
    foreach ($name in @($r.requiredFiles) + @('manduo-app.exe','manduo-cli.exe','manduo-mcp.exe','Qt6Quick.dll','platforms/qwindows.dll','mlt-7.dll')) {
        if ($name -match '(^|[\\/])\.\.?([\\/]|$)|^[\\/]|:' -or !(Test-Path -LiteralPath (Join-Path $Payload $name) -PathType Leaf)) {
            throw "Invalid or missing Manduo file: $name"
        }
    }
    foreach ($name in @('manduo-app.exe','manduo-cli.exe','manduo-mcp.exe')) {
        $stream = [IO.File]::OpenRead((Join-Path $Payload $name))
        $sha = [Security.Cryptography.SHA256]::Create()
        try { $hash = [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '') }
        finally { $sha.Dispose(); $stream.Dispose() }
        if ($hash -ne $r.programs.$name -or ($name -eq 'manduo-app.exe' -and $hash -ne $r.executableSha256)) {
            throw "Manduo digest mismatch: $name"
        }
    }
    return $r
}
