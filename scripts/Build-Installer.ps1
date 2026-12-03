<#
.SYNOPSIS
  Builds the Djehuti Engine Windows installer (Inno Setup). The ONE implementation: the release workflow calls this same script.

.DESCRIPTION
  1. (optional, -Build) builds the needed targets one at a time at low priority via Build-Target.ps1. By default NOTHING is
     compiled: the compiled binaries already in the build directory are packaged.
  2. Assembles the distribution in <OutputDir>\stage: app\ (the Engine) and services\ (the shared suite storage service).
  3. Validates that every required file is present, writes distribution-manifest.json.
  4. Generates the wizard images and icon from the approved branding artwork.
  5. Runs the Inno Setup compiler on installer\DjehutiEngine.iss.
  6. Prints the absolute path of the installer.

.PARAMETER Version        X.Y.Z. Required (the release workflow passes the version from the tag).
.PARAMETER Configuration  Release (default; what a public release is) or Debug (local evaluation only; see docs/INSTALLER.md).
.PARAMETER BuildDir       CMake build directory (default: build beside this script's repository).
.PARAMETER OutputDir      Where stage\ and the installer go (default: <BuildDir>\installer-output).
.PARAMETER Build          Build the required targets first (single target at a time, low priority).
.PARAMETER InnoSetupPath  Folder holding ISCC.exe. Otherwise ISCC_PATH, PATH, then the usual install locations.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [ValidatePattern('^\d+\.\d+\.\d+$')] [string] $Version,
    [ValidateSet('Release', 'Debug')] [string] $Configuration = 'Release',
    [string] $BuildDir,
    [string] $OutputDir,
    [switch] $Build,
    [string] $InnoSetupPath
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
if (-not $BuildDir) { $BuildDir = Join-Path $repo 'build' }
$BuildDir = (Resolve-Path $BuildDir).Path
if (-not $OutputDir) { $OutputDir = Join-Path $BuildDir 'installer-output' }
$null = New-Item -ItemType Directory -Force -Path $OutputDir
$OutputDir = (Resolve-Path $OutputDir).Path

function Fail([string] $message) { Write-Host "ERROR: $message" -ForegroundColor Red; exit 1 }

# --- 1. optional build ---------------------------------------------------------------------------------------------------------
if ($Build) {
    foreach ($target in 'CreationEngineEditor', 'CreationEngineDistributionTemplates') {
        Write-Host "Building $target ($Configuration)..."
        & (Join-Path $PSScriptRoot 'Build-Target.ps1') -Target $target -Configuration $Configuration
        if ($LASTEXITCODE -ne 0) { Fail "Build of $target failed (see build\logs\$target.log)." }
    }
}

# --- 2. assemble the distribution ----------------------------------------------------------------------------------------------
$editorDir = Join-Path $BuildDir "CreationEngineEditor_artefacts\$Configuration"
$templates = Join-Path $BuildDir "runtime-templates\$Configuration"
$stage = Join-Path $OutputDir 'stage'
$appStage = Join-Path $stage 'app'
$serviceStage = Join-Path $stage 'services'
$serviceName = 'DjehutiSuiteVfsService.exe'

if (-not (Test-Path (Join-Path $editorDir 'DjehutiEngineEditor.exe'))) {
    Fail "No $Configuration Editor at $editorDir. Build it (Build-Target.ps1 -Target CreationEngineEditor) or pass -Build."
}
foreach ($role in 'client', 'server') {
    if (-not (Test-Path (Join-Path (Join-Path $templates $role) 'runtime-template.json'))) {
        Fail "No $Configuration $role runtime template at $templates. Build the CreationEngineDistributionTemplates target or pass -Build."
    }
}

if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
$null = New-Item -ItemType Directory -Force -Path $appStage, $serviceStage

# The Editor folder holds build by-products and the service copy that the build stages beside it. Take only what ships.
$exclude = @('*.pdb', '*.exp', '*.lib', '*.ilk', '*.iobj', '*.ipdb', 'export-templates.json', $serviceName)
Get-ChildItem $editorDir -Directory | Where-Object { $_.Name -ne 'logs' } | Copy-Item -Destination $appStage -Recurse -Force
Get-ChildItem $editorDir -File | Where-Object {
    $name = $_.Name
    -not ($exclude | Where-Object { $name -like $_ })
} | Copy-Item -Destination $appStage -Force
Get-ChildItem $appStage -Recurse -File -Include '*.pdb', '*.ilk' | Remove-Item -Force

# Runtime templates for the Player and Server (what "export game" uses).
Copy-Item $templates (Join-Path $appStage "runtime-templates\$Configuration") -Recurse -Force

# Documents and licences.
Copy-Item (Join-Path $repo 'README.md'), (Join-Path $repo 'LICENSE') $appStage -Force
Copy-Item (Join-Path $repo 'docs\THIRD-PARTY-NOTICES.txt') $appStage -Force
$licenses = Join-Path $templates 'client\licenses'
if (Test-Path $licenses) { Copy-Item $licenses (Join-Path $appStage 'licenses') -Recurse -Force }

# The shared suite storage service (+ the zlib it loads). Released with the Engine; installed into the suite's Services folder.
$service = Join-Path $editorDir $serviceName
if (-not (Test-Path $service)) { Fail "The storage service ($serviceName) is not beside the Editor in $editorDir. The Editor build stages it." }
Copy-Item $service $serviceStage -Force

# Visual C++ runtime. A Release build needs it on a clean machine: ship it app-local (Microsoft's redistributable files).
# A Debug build needs the DEBUG runtime, which Microsoft does not allow to be redistributed: Debug installers only work on a
# machine that has Visual Studio / the Windows SDK. That is stated in docs/INSTALLER.md; it is why public releases are Release.
if ($Configuration -eq 'Release') {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $crt = $null
    if (Test-Path $vswhere) {
        $vs = & $vswhere -latest -products * -property installationPath
        if ($vs) {
            $crt = Get-ChildItem (Join-Path $vs 'VC\Redist\MSVC') -Directory -ErrorAction SilentlyContinue |
                Where-Object { $_.Name -match '^\d+\.' } | Sort-Object Name -Descending |
                ForEach-Object { Get-ChildItem (Join-Path $_.FullName 'x64') -Directory -Filter 'Microsoft.VC*.CRT' -ErrorAction SilentlyContinue } |
                Select-Object -First 1
        }
    }
    if (-not $crt) { Fail "Could not find the Visual C++ redistributable runtime (Microsoft.VC*.CRT) in a Visual Studio install." }
    Copy-Item (Join-Path $crt.FullName '*.dll') $appStage -Force
    Copy-Item (Join-Path $crt.FullName '*.dll') $serviceStage -Force
    Write-Host "Visual C++ runtime: $($crt.FullName)"
} else {
    Write-Host "WARNING: Debug distribution: no Visual C++ runtime shipped; it runs only where Visual Studio's debug runtime is installed." -ForegroundColor Yellow
}

# --- 3. validate + manifest ----------------------------------------------------------------------------------------------------
$required = @(
    'app\DjehutiEngineEditor.exe', 'app\plugins\EngineLifecycle.frust', 'app\plugins\CoreNodes.frust',
    'app\plugins\CoreNodesLibrary.frust', 'app\EnginePack\pack.json', 'app\README.md', 'app\LICENSE',
    'app\THIRD-PARTY-NOTICES.txt',
    "app\runtime-templates\$Configuration\client\DjehutiGamePlayer.exe",
    "app\runtime-templates\$Configuration\client\runtime-template.json",
    "app\runtime-templates\$Configuration\client\shaders",
    "app\runtime-templates\$Configuration\server\CreationEngineServer.exe",
    "app\runtime-templates\$Configuration\server\runtime-template.json",
    "services\$serviceName")
$missing = $required | Where-Object { -not (Test-Path (Join-Path $stage $_)) }
if ($missing) { Fail ("The distribution is incomplete. Missing: " + ($missing -join ', ')) }

$commit = (& git -C $repo rev-parse HEAD 2>$null)
if (-not $commit) { $commit = 'unknown' }
$files = Get-ChildItem $stage -Recurse -File | ForEach-Object {
    [ordered]@{ path = $_.FullName.Substring($stage.Length + 1).Replace('\', '/'); bytes = $_.Length }
}
$manifest = [ordered]@{
    product = 'Djehuti Engine'; version = $Version; configuration = $Configuration; sourceCommit = $commit
    builtUtc = (Get-Date).ToUniversalTime().ToString('o'); files = $files
}
$manifest | ConvertTo-Json -Depth 5 | Set-Content -Encoding UTF8 (Join-Path $appStage 'distribution-manifest.json')
Write-Host ("Distribution assembled: {0} files, {1:N1} MB." -f $files.Count, ((Get-ChildItem $stage -Recurse -File | Measure-Object Length -Sum).Sum / 1MB))

# --- 4. branding (generated from the approved artwork; nothing is invented) --------------------------------------------------
$branding = Join-Path $OutputDir 'branding'
$null = New-Item -ItemType Directory -Force -Path $branding
Add-Type -AssemblyName System.Drawing
$icon = Join-Path $repo 'assets\branding\icon.png'
$art = Join-Path $repo '..\..\shared\UI\assets\creation_engine.png'
foreach ($asset in $icon, $art) { if (-not (Test-Path $asset)) { Fail "Missing approved branding asset: $asset" } }

function Resize-Png([System.Drawing.Image] $source, [int] $size) {
    $bitmap = New-Object System.Drawing.Bitmap $size, $size, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bitmap)
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
    $g.DrawImage($source, 0, 0, $size, $size)
    $g.Dispose()
    $bitmap
}

# Windows icon (PNG-compressed entries, 16..256 px) from the Engine's own icon.
$source = [System.Drawing.Image]::FromFile($icon)
$sizes = 256, 48, 32, 16
$images = foreach ($size in $sizes) {
    $bitmap = Resize-Png $source $size
    $stream = New-Object System.IO.MemoryStream
    $bitmap.Save($stream, [System.Drawing.Imaging.ImageFormat]::Png)
    $bitmap.Dispose()
    ,$stream.ToArray()
}
$ico = New-Object System.IO.MemoryStream
$writer = New-Object System.IO.BinaryWriter $ico
$writer.Write([uint16]0); $writer.Write([uint16]1); $writer.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $s = $sizes[$i]
    $writer.Write([byte]($(if ($s -ge 256) { 0 } else { $s }))); $writer.Write([byte]($(if ($s -ge 256) { 0 } else { $s })))
    $writer.Write([byte]0); $writer.Write([byte]0); $writer.Write([uint16]1); $writer.Write([uint16]32)
    $writer.Write([uint32]$images[$i].Length); $writer.Write([uint32]$offset)
    $offset += $images[$i].Length
}
foreach ($image in $images) { $writer.Write($image) }
$writer.Flush()
[System.IO.File]::WriteAllBytes((Join-Path $branding 'djehuti-engine.ico'), $ico.ToArray())

# Wizard panel (164x314): the suite's Engine artwork on its own background colour. Small image (55x55): the Engine icon.
$artImage = [System.Drawing.Image]::FromFile($art)
$edge = ([System.Drawing.Bitmap]$artImage).GetPixel(2, 2)
$panel = New-Object System.Drawing.Bitmap 164, 314, ([System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
$g = [System.Drawing.Graphics]::FromImage($panel)
$g.Clear($edge)
$g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
$g.DrawImage($artImage, 0, 75, 164, 164)
$g.Dispose()
$panel.Save((Join-Path $branding 'wizard-large.bmp'), [System.Drawing.Imaging.ImageFormat]::Bmp)
$small = Resize-Png $source 55
$flat = New-Object System.Drawing.Bitmap 55, 55, ([System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
$g = [System.Drawing.Graphics]::FromImage($flat); $g.Clear([System.Drawing.Color]::White); $g.DrawImage($small, 0, 0, 55, 55); $g.Dispose()
$flat.Save((Join-Path $branding 'wizard-small.bmp'), [System.Drawing.Imaging.ImageFormat]::Bmp)
$small.Dispose(); $flat.Dispose(); $panel.Dispose(); $artImage.Dispose(); $source.Dispose()

# --- 5. Inno Setup compiler ---------------------------------------------------------------------------------------------------
$candidates = @()
if ($InnoSetupPath) { $candidates += $InnoSetupPath }
if ($env:ISCC_PATH) { $candidates += $env:ISCC_PATH }
$candidates += 'D:\tools\InnoSetup6', "${env:ProgramFiles(x86)}\Inno Setup 6", "$env:ProgramFiles\Inno Setup 6"
$iscc = $candidates | ForEach-Object { Join-Path $_ 'ISCC.exe' } | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { $found = Get-Command ISCC.exe -ErrorAction SilentlyContinue; if ($found) { $iscc = $found.Source } }
if (-not $iscc) { Fail "Inno Setup 6 (ISCC.exe) was not found. Install it (see docs/INSTALLER.md) or pass -InnoSetupPath." }
Write-Host "Inno Setup compiler: $iscc"

$installerDir = Join-Path $OutputDir 'installer'
$null = New-Item -ItemType Directory -Force -Path $installerDir
$expected = Join-Path $installerDir "DjehutiEngine-$Version-Windows-x64-Setup.exe"
if (Test-Path $expected) { Remove-Item $expected -Force }
$logFile = Join-Path $OutputDir 'iscc.log'
# The licence page is read by Inno as ANSI unless the file has a UTF-8 byte-order mark (LICENSE contains the copyright sign).
$licenseFile = Join-Path $OutputDir 'LICENSE.txt'
[System.IO.File]::WriteAllText($licenseFile, [System.IO.File]::ReadAllText((Join-Path $repo 'LICENSE')), (New-Object System.Text.UTF8Encoding $true))
$arguments = @(
    "/DAppVersion=$Version", "/DStageDir=$stage", "/DOutputDir=$installerDir", "/DBrandingDir=$branding",
    "/DLicenseFile=$licenseFile", "/DSourceCommit=$commit", "/DConfiguration=$Configuration",
    (Join-Path $repo 'installer\DjehutiEngine.iss'))
& $iscc @arguments *> $logFile
if ($LASTEXITCODE -ne 0) {
    Get-Content $logFile -Tail 25
    Fail "Inno Setup failed (exit $LASTEXITCODE). Full log: $logFile"
}
if (-not (Test-Path $expected)) { Fail "Inno Setup reported success but $expected was not produced." }

$item = Get-Item $expected
Write-Host ""
Write-Host "Installer:     $($item.FullName)"
Write-Host ("Size:          {0:N1} MB" -f ($item.Length / 1MB))
Write-Host "Version:       $Version"
Write-Host "Configuration: $Configuration"
Write-Host "Commit:        $commit"
