#requires -Version 7.0
param(
    [Parameter(Mandatory)][string]$Build,
    [string]$MakeAppx = 'MakeAppx.exe'
)
$ErrorActionPreference = 'Stop'
$Build = (Resolve-Path -LiteralPath $Build).Path
$MakeAppx = (Get-Command $MakeAppx -CommandType Application).Source
$dest = Join-Path $Build ('unsigned-' + [guid]::NewGuid().ToString('N'))
$check = Join-Path $dest 'validation-only'
# Local file staging only. No package deployment, signing or registration.
& cmake --install $Build --config Release --prefix "$dest/external"
if ($LASTEXITCODE) { throw 'Failed to stage external files' }
foreach ($app in 'Zip','View') {
    $name = "Astra${app}Menu"
    if (-not (Test-Path -LiteralPath "$dest/external/$app/$name.png")) { continue }
    $manifest = "$Build/package/$app/AppxManifest.xml"
    $payload = "$check/$app"
    $identity = "$check/$app-identity"
    New-Item -ItemType Directory -Path $payload,$identity | Out-Null
    Copy-Item -LiteralPath $manifest -Destination $payload
    Copy-Item -LiteralPath $manifest -Destination $identity
    foreach ($file in "$name.png","$name.exe",'AstraModern.dll') {
        Copy-Item -LiteralPath "$dest/external/$app/$file" -Destination $payload
    }
    # First validate schema and file references with all external content present.
    & $MakeAppx pack /d $payload /p "$check/$app.full.msix"
    if ($LASTEXITCODE) { throw "$app payload validation failed" }
    # Identity-only package deliberately omits binaries and logos.
    & $MakeAppx pack /nv /d $identity /p "$dest/$name.msix"
    if ($LASTEXITCODE) { throw "$app sparse packaging failed" }
    $zip = [IO.Compression.ZipFile]::OpenRead("$dest/$name.msix")
    try {
        $entry = $zip.GetEntry('AppxManifest.xml')
        if (!$entry -or ($zip.Entries.FullName -match '\.(dll|exe|png|p7x)$')) {
            throw "$app unexpected sparse package contents"
        }
        $reader = [IO.StreamReader]::new($entry.Open())
        try { [xml]$xml = $reader.ReadToEnd() } finally { $reader.Dispose() }
        $application = $xml.Package.Applications.Application
        if ($xml.Package.Identity.Name -ne "AstraSuite.$name" -or
            $application.Id -ne $name -or
            $xml.Package.Properties.AllowExternalContent -ne 'true') {
            throw "$app invalid package identity"
        }
    } finally { $zip.Dispose() }
}
Write-Output "Unsigned packages and external files: $dest"
