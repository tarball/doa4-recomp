# Builds a release for players: build\package\doa4-recomp\ and a zip of it (ANALYSIS.md, Phase 5, Packaging, The
# launcher). It holds the game's code, recompiled, and the version patch that plays the original 1.0 disc, but none of the
# game's files: players bring their disc image, which the launcher checks and the game reads its files from.
#   DOA4 Launcher.exe                      what players start (runtime/launcher/)
#   doa4.exe, doa4_ppc.dll                 the game's executable and its code module (the Release build's)
#   doa4_1.0.vpatch                        what plays a 1.0 disc as Rev 1 (runtime/disc_image.h)
#   FFmpeg's DLLs                          its audio decoder
#   README.txt (tools\release_readme.txt's), licenses\
# It stops if anything else is in it.
# Usage: powershell -ExecutionPolicy Bypass -File tools\package.ps1 -VersionPatch <file> [-Version <name>] [-NoBuild]
#   [-NoZip]
#   -Version names the release (default: git describe): a release's is its tag in the release repository, its date,
#   time and commit (v2026.10.30.115807-f2e1697), which the README's source link names. -VersionPatch is the version
#   patch (tools\versionpatch.py's, made from the two discs: game-derived, so tools\release.ps1 builds it for each
#   release, and it's never committed). Every release has it, as its README says: without it a release would play Rev 1
#   discs only, as a build from source does. -NoBuild packages the Release build as it is.
param(
    [string]$Version = '',
    [string]$VersionPatch = '',
    [switch]$NoBuild,
    [switch]$NoZip
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
# The game: CMakeLists.txt's GAME_PREFIX, the executable and the launcher (GAME_LAUNCHER); the version patch's file
# (runtime/disc_image.cpp's other version). What players read is the game's own, in tools\release_readme.txt.
$prefix = 'DOA4'
$executable = 'doa4'
$launcher = "$prefix Launcher.exe"
$folderName = 'doa4-recomp'
$versionPatchName = "$($executable)_1.0.vpatch"
# The release repository, a commit and a tag a release.
$sourceRepository = 'https://github.com/tarball/doa4-recomp'

# XenonRecomp: XENONRECOMP_ROOT, else beside this checkout, else (in a worktree) beside the main checkout, as env.cmd.
# Its licenses, and those of what it puts in the game's code, go in the release.
$xenonRecomp = $env:XENONRECOMP_ROOT
if (-not $xenonRecomp) {
    $xenonRecomp = Join-Path (Split-Path $root -Parent) 'XenonRecomp'
    if (-not (Test-Path (Join-Path $xenonRecomp 'thirdparty\simde'))) {
        $common = (& git -C $root rev-parse --path-format=absolute --git-common-dir).Trim()
        $xenonRecomp = Join-Path (Split-Path (Split-Path $common -Parent) -Parent) 'XenonRecomp'
    }
}
if (-not (Test-Path (Join-Path $xenonRecomp 'LICENSE.md'))) { throw "No XenonRecomp checkout in $xenonRecomp (set XENONRECOMP_ROOT)" }
$ffmpeg = Join-Path $root 'third_party\ffmpeg'
if (-not (Test-Path (Join-Path $ffmpeg 'LICENSE.txt'))) { throw "FFmpeg isn't in $ffmpeg (run tools\getffmpeg.ps1): without it the game has no XMA audio." }
if (-not $VersionPatch) { throw "Releases play the 1.0 disc with the version patch: give -VersionPatch <$versionPatchName> (tools\release.ps1 makes it)." }
if (-not (Test-Path -LiteralPath $VersionPatch -PathType Leaf)) { throw "There's no version patch $VersionPatch." }
$magic = [System.Text.Encoding]::ASCII.GetString([System.IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $VersionPatch).Path), 0, 4)
if ($magic -ne 'VPAT') { throw "$VersionPatch isn't a version patch." }

if (-not $NoBuild) {
    $env:XENONRECOMP_ROOT = $xenonRecomp
    & cmd.exe /c call (Join-Path $root 'build.cmd') Release
    if ($LASTEXITCODE) { throw 'The build failed.' }
}
$build = Join-Path $root 'build\Release'
$module = "$($executable)_ppc.dll"
foreach ($file in "$executable.exe", $module, $launcher) {
    if (-not (Test-Path (Join-Path $build $file))) { throw "No $file in ${build}: build.cmd Release first" }
}
# The commit (or a version tag), not the release/<name> tags that record a release's commit, whose slash a file name
# can't have.
if (-not $Version) { $Version = (& git -C $root describe --always --dirty --tags --exclude 'release/*').Trim() }
# A release's source is its tag in the release repository (the first releases' names have the date alone).
$source = if ($Version -match '^v\d{4}\.\d{2}\.\d{2}(\.\d{6})?-[0-9a-f]{7,}$') { "$sourceRepository/tree/$Version" } else { $sourceRepository }

$packages = Join-Path $root 'build\package'
$package = Join-Path $packages $folderName
if (Test-Path $package) { Remove-Item -Recurse -Force $package }
$licenses = Join-Path $package 'licenses'
New-Item -ItemType Directory -Force $licenses | Out-Null

# The launcher, the game's executable and code, and FFmpeg's DLLs: the Release build's.
$dlls = @(Get-ChildItem (Join-Path $build '*.dll') | Where-Object { $_.Name -ne $module })
Copy-Item (Join-Path $build $launcher), (Join-Path $build "$executable.exe"), (Join-Path $build $module) $package
$dlls | Copy-Item -Destination $package
$moduleHash = (Get-FileHash (Join-Path $package $module) -Algorithm SHA256).Hash.ToLowerInvariant()
# The version patch, beside the game's executable, where it looks for it.
Copy-Item -LiteralPath $VersionPatch (Join-Path $package $versionPatchName)
$patchHash = (Get-FileHash (Join-Path $package $versionPatchName) -Algorithm SHA256).Hash.ToLowerInvariant()

# Licenses: this project's, the GPL-3.0 (LICENSE), and those of what's shipped or compiled in. In doa4.exe: xxHash
# (BSD-2), and parts that follow Xenia's (BSD-3-Clause: tools\licenses\xenia.txt); in the game's code module:
# XenonRecomp's ppc_context.h (MIT) and simde (MIT); beside them: FFmpeg (LGPL). The LZMA SDK's decoder in doa4.exe and
# the launcher (third_party\lzma) is in the public domain, so it has no license to ship.
Copy-Item (Join-Path $root 'LICENSE') (Join-Path $licenses "$folderName (GPL-3.0).txt")
$third = Join-Path $xenonRecomp 'thirdparty'
Copy-Item (Join-Path $xenonRecomp 'LICENSE.md') (Join-Path $licenses 'XenonRecomp.txt')
Copy-Item (Join-Path $third 'simde\COPYING') (Join-Path $licenses 'simde.txt')
Copy-Item (Join-Path $third 'xxHash\LICENSE') (Join-Path $licenses 'xxHash.txt')
Copy-Item (Join-Path $root 'tools\licenses\xenia.txt') (Join-Path $licenses 'Xenia.txt')
$ffmpegBuild = [regex]::Match((Get-Content -Raw (Join-Path $root 'tools\getffmpeg.ps1')), "(?m)^\`$name = '([^']+)'").Groups[1].Value
$ffmpegLicense = (Get-Content -Raw (Join-Path $ffmpeg 'LICENSE.txt')).TrimEnd()
Set-Content (Join-Path $licenses 'FFmpeg.txt') -Encoding UTF8 ("The FFmpeg DLLs are BtbN's LGPL build $ffmpegBuild " +
    "(https://github.com/BtbN/FFmpeg-Builds, which has its build scripts), from FFmpeg's source at " +
    "https://git.ffmpeg.org/ffmpeg.git. Their license:`r`n`r`n$ffmpegLicense")

# The README: tools\release_readme.txt, the game's own text, with the release's name and source filled in. Plain ASCII,
# with Windows' line ends, for any text editor.
$readme = [System.IO.File]::ReadAllText((Join-Path $PSScriptRoot 'release_readme.txt'), [System.Text.Encoding]::UTF8)
$readme = $readme.Replace('{{VERSION}}', $Version).Replace('{{SOURCE}}', $source)
if ($readme -match '\{\{\w+\}\}') { throw "tools\release_readme.txt has $($Matches[0]), which package.ps1 doesn't fill in." }
if ($readme -match '[^\x00-\x7F]') { throw "tools\release_readme.txt has $($Matches[0]), which isn't ASCII." }
Set-Content (Join-Path $package 'README.txt') -Encoding ASCII -NoNewline ($readme -replace "`r?`n", "`r`n")

# Only these files: the game's code, but nothing else of the game (its data, the generated source, build files) nor of a
# player's folder.
$expected = @($launcher, "$executable.exe", $module, $versionPatchName, 'README.txt', 'licenses') + @($dlls | ForEach-Object Name)
$unexpected = @(Get-ChildItem $package | Where-Object { $expected -notcontains $_.Name })
if ($unexpected.Count) { throw "Unexpected files in the package: $($unexpected.Name -join ', ')" }
$notShipped = @(Get-ChildItem -Recurse $package | Where-Object {
    $_.Extension -in '.xex', '.pe', '.iso', '.cpp', '.obj', '.lib', '.pdb' -or
    ($_.PSIsContainer -and $_.Name -in 'ppc', 'obj', 'private', 'data', 'dumps', 'cache', 'content') })
if ($notShipped.Count) { throw "The package holds what it mustn't: $($notShipped.FullName -join ', ')" }

$files = @(Get-ChildItem -Recurse -File $package)
'{0}: {1} files, {2:N1} MB' -f $package, $files.Count, (($files | Measure-Object Length -Sum).Sum / 1MB)
$files | Group-Object { ($_.FullName.Substring($package.Length + 1) -split '\\')[0] } | ForEach-Object {
    '  {0,-24} {1,5} files {2,8:N1} MB' -f $_.Name, $_.Count, (($_.Group | Measure-Object Length -Sum).Sum / 1MB)
}
"The game's code: $module, SHA-256 $moduleHash"
"The version patch: $versionPatchName, SHA-256 $patchHash"
if ($NoZip) { return }
$zip = Join-Path $packages "$folderName-$Version.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
# Each file by its path in the zip, with forward slashes, as the zip format has them: Compress-Archive and
# ZipFile.CreateFromDirectory write backslashes in Windows PowerShell 5.1 (.NET Framework's default for programs made for
# its older versions), which Windows and 7-Zip read as folders but other tools, on Linux, as part of a file's name.
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$archive = [System.IO.Compression.ZipFile]::Open($zip, [System.IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($file in $files) {
        $entry = "$folderName/" + $file.FullName.Substring($package.Length + 1).Replace('\', '/')
        [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $file.FullName, $entry, [System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
    }
}
finally { $archive.Dispose() }
"Packaged $zip ($([math]::Round((Get-Item $zip).Length / 1MB, 1)) MB)"
