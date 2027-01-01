#requires -Version 7
[CmdletBinding()]
param(
    [ValidateSet('AstraZip')][string]$App='AstraZip',
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$Qt,
    [Parameter(Mandatory)][string]$Destination,
    [string]$SevenZip="$env:ProgramFiles\7-Zip",
    [string]$Iscc='ISCC.exe',
    [string]$Version='2.3.0',
    [switch]$StageOnly,
    [switch]$Update
)
$ErrorActionPreference = 'Stop'
$root=Split-Path -Parent $PSScriptRoot
$kind=$App.Substring(5).ToLowerInvariant()
$Qt=(Resolve-Path -LiteralPath $Qt).Path
$Build=(Resolve-Path -LiteralPath $Build).Path
$Destination=[IO.Path]::GetFullPath($Destination)
$stage=Join-Path $Destination $App
$hadData=$false
if (Test-Path -LiteralPath $stage) {
    if (-not $Update) {
        throw "Use an empty package directory. $stage already exists. Pass -Update -StageOnly to update in place while preserving Data\."
    }
    if (-not $StageOnly) {
        throw "-Update requires -StageOnly so an existing Data\ directory is never bundled into release archives or installers."
    }
    $hadData = Test-Path -LiteralPath (Join-Path $stage 'Data')
} else {
    New-Item -ItemType Directory -Path $stage |Out-Null
}
function Copy-BundleFile([string]$source, [string]$folder='') {
    $dest=Join-Path $stage $folder
    [IO.Directory]::CreateDirectory($dest)|Out-Null
    Copy-Item -LiteralPath $source -Destination $dest -Force -ErrorAction Stop
}
Copy-BundleFile "$Build\$kind\$App.exe"
$modules=@('Core','Gui','Widgets','Svg')
$modules+='Network'
if ($kind -eq 'view') { $modules+='PrintSupport' }
foreach($m in $modules) { Copy-BundleFile "$Qt\bin\Qt6$m.dll" }
$compiler=Split-Path -Parent (Get-Command g++.exe -CommandType Application |Select-Object -First 1).Source
foreach($runtime in 'libstdc++-6.dll','libwinpthread-1.dll','libgcc_s_seh-1.dll') {
    Copy-BundleFile "$compiler\$runtime"
}
Copy-BundleFile "$Qt\plugins\platforms\qwindows.dll" 'platforms'
Copy-BundleFile "$Qt\plugins\styles\qmodernwindowsstyle.dll" 'styles'
Copy-BundleFile "$Qt\plugins\iconengines\qsvgicon.dll" 'iconengines'
$formats=@('qgif','qjpeg','qico','qwebp','qsvg')
if ($kind -eq 'view') {
    $formats+=@('qtiff','qtga','qicns','qwbmp')
    Copy-BundleFile "$Build\imageformats\AstraImageFormats.dll" 'imageformats'
    foreach ($codec in @{pro='AstraPhotoFormats';exr='AstraExr';bpg='AstraBpg'}.GetEnumerator()) {
        $file=Join-Path "$Build\imageformats" ($codec.Value+'.dll')
        if(Test-Path -LiteralPath $file) {
            Copy-BundleFile $file 'imageformats'
            [IO.Directory]::CreateDirectory("$stage\licenses")|Out-Null
            Copy-Item -LiteralPath "$root\codecs\$($codec.Key)\licenses" -Destination "$stage\licenses\$($codec.Value)" -Recurse
            if($codec.Key -eq 'bpg') {
                Copy-BundleFile "$Build\libde265.dll"
                Copy-BundleFile "$root\codecs\bpg\build-libde265.ps1" 'licenses\AstraBpg'
            }
        }
    }
    if (Test-Path -LiteralPath "$Build\view\libraw.dll") {
        Copy-BundleFile "$Build\view\libraw.dll"
        [IO.Directory]::CreateDirectory("$stage\licenses")|Out-Null
        Copy-Item -LiteralPath "$root\codecs\raw\licenses" -Destination "$stage\licenses\AstraRaw" -Recurse
        Copy-Item -LiteralPath "$root\codecs\raw\dependency" -Destination "$stage\licenses\AstraRaw" -Recurse
        Copy-BundleFile "$root\codecs\raw\build-libraw.ps1" 'licenses\AstraRaw'
    }
    if (Test-Path -LiteralPath "$Build\view\libheif.dll") {
        Copy-BundleFile "$Build\view\libheif.dll"
        [IO.Directory]::CreateDirectory("$stage\licenses")|Out-Null
        Copy-Item -LiteralPath "$root\codecs\heif\licenses" -Destination "$stage\licenses\AstraHeif" -Recurse
        Copy-BundleFile "$root\codecs\heif\build-libheif.ps1" 'licenses\AstraHeif'
        if (!(Test-Path -LiteralPath "$stage\libde265.dll")) {
            Copy-BundleFile "$Build\view\libde265.dll"
            Copy-Item -LiteralPath "$root\codecs\bpg\licenses" -Destination "$stage\licenses\AstraBpg" -Recurse
            Copy-BundleFile "$root\codecs\bpg\build-libde265.ps1" 'licenses\AstraBpg'
        }
    }
}
foreach ($f in $formats) { Copy-BundleFile "$Qt\plugins\imageformats\$f.dll" 'imageformats' }
Copy-BundleFile "$Qt\plugins\networkinformation\qnetworklistmanager.dll" 'networkinformation'
Copy-BundleFile "$Qt\plugins\tls\qschannelbackend.dll" 'tls'
if ($kind -ne 'lyrics') {
    foreach ($f in '7z.exe','7z.dll') { Copy-BundleFile "$SevenZip\$f" }
    if ($App -eq 'AstraZip') {
        Copy-BundleFile "$SevenZip\7z.sfx"
        Copy-BundleFile "$Build\zip\AstraZipThumbnail.dll"
        Copy-BundleFile "$Build\zip\AstraZipThumbnailSetup.exe"
    }
    Copy-BundleFile "$SevenZip\License.txt" 'licenses\7-Zip'
}
Copy-BundleFile "$Qt\translations\qtbase_zh_CN.qm" 'translations'
@('[Paths]','Prefix=.','Plugins=.','Translations=translations')|Set-Content -LiteralPath "$stage\qt.conf" -Encoding ascii
Copy-BundleFile "$root\LICENSE"
Copy-BundleFile "$root\THIRD_PARTY.md"
Get-ChildItem -LiteralPath "$root\licenses" -File | Where-Object {
    ($_.Name -ne 'zlib.txt' -or $kind -in 'view','zip') -and
    ($_.Name -ne 'LGPL-2.1.txt' -or $kind -ne 'lyrics')
} | ForEach-Object { Copy-BundleFile $_.FullName 'licenses' }
if ($kind -eq 'lyrics') {Copy-BundleFile "$root\lyrics\art\Lucide.txt" 'licenses'}
if ($kind -eq 'zip') {Copy-BundleFile "$root\zip\third_party\libdeflate\COPYING" 'licenses\libdeflate'}
if ($kind -eq 'zip') {Copy-BundleFile "$root\zip\third_party\libzpaq\COPYING" 'licenses\libzpaq'}
if ($kind -eq 'zip' -and -not $Update) {
    # A new portable package starts with public key bindings only.
    [IO.Directory]::CreateDirectory("$stage\Data") | Out-Null
    [IO.File]::Copy("$PSScriptRoot\bandizip-keys.ini", "$stage\Data\AstraZip.ini", $false)
}
if ($kind -eq 'view') {
    Copy-Item -LiteralPath "$root\codecs\licenses" -Destination "$stage\licenses\AstraImageFormats" -Recurse -Force
}
if ($Update -and $hadData) {
    Write-Host "Updated $stage in place; existing Data\ directory was preserved untouched."
}
if ($StageOnly) {return}
$archive=Join-Path $Destination "$App-$Version-win11-x64-portable.zip"
Push-Location $Destination
try {
    & "$SevenZip\7z.exe" a -tzip -mx=7 -mtc=off -bd -bso0 $archive $App
    if ($LASTEXITCODE) { throw "ZIP packaging failed" }
} finally { Pop-Location }
& $Iscc '/Qp' "/DApp=$App" "/DVersion=$Version" "/DPayload=$stage" "/DOutput=$Destination" "/DAppIcon=$root\art\$kind.ico" "$PSScriptRoot\windows.iss"
if ($LASTEXITCODE) { throw "Inno Setup build failed" }
