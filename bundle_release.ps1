# Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program; if not, write to the Free Software Foundation, Inc.,
# 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
#

<#
.SYNOPSIS
    Bundles a Release build of QuakeRay into a distributable ZIP archive.

.DESCRIPTION
    Packages quakeray.exe, the runtime DLLs, the id1 engine assets
    (qray.pkz -- the shaders, textures with the material textures and the model
    skins, luma and gloss maps among them, the axe cursor artwork, the GUI font
    and the BlueNoise / WaterNormal tables -- and the loose qray.materials.yaml
    edited by the standalone editor), the standard config as id1/config.cfg, and the
    documentation into a single ZIP ready for distribution.

    The engine binary is taken from the Release configuration, which is built
    without debug information. Debug artifacts (.pdb/.ilk/.map) are never
    included.

    Original game data (PAK0.PAK / PAK1.PAK, music) is NOT bundled and must be
    supplied by the end user from their own copy of Quake.

.PARAMETER Config
    Build configuration directory under build\ to bundle from.
    Defaults to "Release".

.PARAMETER Version
    Version string used for the archive name. If empty, it is read from
    Quake\quakedef.h (ENGINE_VERSION + ENGINE_VER_PATCH).

.PARAMETER BuildDir
    Optional explicit build directory. Defaults to build\<Config>.

.PARAMETER OutDir
    Directory (relative to the repo root) where the ZIP is written.
    Defaults to "dist".

.EXAMPLE
    .\bundle_release.ps1
    .\bundle_release.ps1 -Config Release -Version 0.10.0
#>
param(
    [string]$Config  = "Release",
    [string]$Version = "",
    [string]$BuildDir = "",
    [string]$OutDir  = "dist"
)

$ErrorActionPreference = "Stop"

$repoRoot = $PSScriptRoot

if (-not $BuildDir) {
    $BuildDir = Join-Path $repoRoot "build\$Config"
}
$BuildDir = (Resolve-Path $BuildDir).Path

$exe = Join-Path $BuildDir "quakeray.exe"
if (-not (Test-Path $exe)) {
    throw "quakeray.exe not found in $BuildDir. Build the Release configuration first: .\build_win.ps1 Release"
}

$gameDir = Join-Path $BuildDir "id1"
if (-not (Test-Path $gameDir)) {
    throw "Runtime assets not found in $gameDir. Run .\build_win.ps1 Release to deploy them."
}

# Resolve the version from the engine header when not supplied explicitly.
$qdef  = Join-Path $repoRoot "Quake\quakedef.h"
$text  = Get-Content $qdef -Raw
$maj   = [regex]::Match($text, 'ENGINE_VERSION\s+([0-9]+(?:\.[0-9]+)?)').Groups[1].Value
$patch = [regex]::Match($text, 'ENGINE_VER_PATCH\s+([0-9]+)').Groups[1].Value
if (-not $maj) { throw "Could not read ENGINE_VERSION from $qdef" }
$buildVersion = "$maj.$patch"
if (-not $Version) { $Version = $buildVersion }

$exeVersion = "$((Get-Item $exe).VersionInfo.FileVersion)".Trim()
if ($exeVersion -ne $buildVersion) {
    throw "quakeray.exe in $BuildDir reports version '$exeVersion' but Quake\quakedef.h says '$buildVersion'. Rebuild first: .\build_win.ps1 $Config"
}

$distDir  = Join-Path $repoRoot $OutDir
$rootName = "QuakeRay-v$Version-win64"
$zipPath  = Join-Path $distDir "$rootName.zip"
$stage    = Join-Path $distDir $rootName

# Reset the staging directory.
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Path $stage -Force | Out-Null

# 1) Engine binary.
Copy-Item $exe (Join-Path $stage "quakeray.exe") -Force
Write-Host "Added quakeray.exe"

# 2) Runtime DLLs only (no debug artifacts).
$dlls = Get-ChildItem $BuildDir -File -Filter "*.dll"
foreach ($dll in $dlls) {
    Copy-Item $dll.FullName (Join-Path $stage $dll.Name) -Force
}
Write-Host "Added $($dlls.Count) DLL(s)"

# 3) id1 runtime assets.
$stageId1 = Join-Path $stage "id1"
New-Item -ItemType Directory -Path $stageId1 -Force | Out-Null

foreach ($f in @("qray.pkz", "qray.materials.yaml")) {
    $src = Join-Path $gameDir $f
    if (Test-Path $src) {
        Copy-Item $src (Join-Path $stageId1 $f) -Force
        Write-Host "Added id1\$f"
    }
    else {
        throw "id1\$f not found in $gameDir. Build the Release configuration first: .\build_win.ps1 Release"
    }
}

$standardConfig = Join-Path $repoRoot "Misc\default.cfg"
if (-not (Test-Path $standardConfig)) {
    throw "Misc\default.cfg not found"
}
Copy-Item $standardConfig (Join-Path $stageId1 "config.cfg") -Force
Write-Host "Added id1\config.cfg"

# 3b) Neutral HRTF dataset next to the executable.
$hrtfSrc = Join-Path $BuildDir "hrtf\quakeray-neutral.mhr"
if (-not (Test-Path $hrtfSrc)) {
    $hrtfSrc = Join-Path $repoRoot "renderer\Assets\audio\quakeray-neutral.mhr"
}
if (Test-Path $hrtfSrc) {
    $stageHrtf = Join-Path $stage "hrtf"
    New-Item -ItemType Directory -Path $stageHrtf -Force | Out-Null
    Copy-Item $hrtfSrc (Join-Path $stageHrtf "quakeray-neutral.mhr") -Force
    Write-Host "Added hrtf\quakeray-neutral.mhr"
}

# 4) Documentation / license.
foreach ($d in @("readme.md", "changelog.md", "LICENSE.txt")) {
    $src = Join-Path $repoRoot $d
    if (Test-Path $src) {
        Copy-Item $src (Join-Path $stage $d) -Force
        Write-Host "Added $d"
    }
}

# 4b) Licence notices for the bundled runtime DLLs.
$licenseDir = Join-Path $stage "licenses"
New-Item -ItemType Directory -Path $licenseDir -Force | Out-Null

$openalNotices = @{
    "COPYING"       = "OpenAL-Soft-LGPL.txt"
    "LICENSE-pffft" = "OpenAL-Soft-pffft.txt"
}
foreach ($notice in $openalNotices.GetEnumerator()) {
    $src = Join-Path $repoRoot "third_party\openal-soft\$($notice.Key)"
    if (Test-Path $src) {
        Copy-Item $src (Join-Path $licenseDir $notice.Value) -Force
        Write-Host "Added licenses\$($notice.Value)"
    }
    else {
        Write-Warning "Skipped licenses\$($notice.Value) (not found in third_party\openal-soft)"
    }
}

$joltLicense = Join-Path $repoRoot "third_party\JoltPhysics\LICENSE"
if (Test-Path $joltLicense) {
    Copy-Item $joltLicense (Join-Path $licenseDir "JoltPhysics-MIT.txt") -Force
    Write-Host "Added licenses\JoltPhysics-MIT.txt"
} else {
    Write-Warning "Skipped licenses\JoltPhysics-MIT.txt (not found in third_party\JoltPhysics)"
}

# 5) Create the ZIP with a top-level QuakeRay-v<version>-win64 folder.
if (Test-Path $zipPath) { Remove-Item $zipPath -Force }

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$zipFs = [System.IO.Compression.ZipFile]::Open($zipPath, [System.IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($file in (Get-ChildItem $stage -Recurse -File)) {
        $rel       = $file.FullName.Substring($stage.Length + 1).Replace('\', '/')
        $entryName = "$rootName/$rel"
        [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
            $zipFs,
            $file.FullName,
            $entryName,
            [System.IO.Compression.CompressionLevel]::Optimal
        ) | Out-Null
    }
}
finally {
    $zipFs.Dispose()
}

# 6) Clean up staging.
Remove-Item $stage -Recurse -Force

Write-Host ""
Write-Host "Created $zipPath"
