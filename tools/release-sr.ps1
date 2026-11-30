# Silent Resident release script.
#
# Packages pc_port/build into SilentResident_<tag>.zip and publishes it on
# SlickAmogus/silent-resident as a release on the silentresident branch, with
# the version.json the launcher reads (zip mode: per-file hashes + zip_url).
# Tags are v<yyyy.MM.dd.N>, so the launcher's default "latest" picks the newest
# by version. Pre-release unless -Full.
#
# Never ships game data: the zip holds only the exe, the launcher, the map DLLs,
# the runtime DLLs the exe imports, pc_port/assets/ and the clean config
# template. The build folder's gamedata/ (disc image, RE1 files, saves) is never
# read, and neither is any ffmpeg DLL (user-supplied, not redistributable).
#
# Usage: .\tools\release-sr.ps1 -NotesFile notes.md [-Full] [-DryRun]

[CmdletBinding()]
param(
    [string]$BuildDir  = "$PSScriptRoot\..\pc_port\build",
    [string]$MingwBin  = "C:\msys64\mingw64\bin",
    [string]$Repo      = "SlickAmogus/silent-resident",
    [string]$Branch    = "silentresident",
    [Parameter(Mandatory = $true)][string]$NotesFile,
    [switch]$Full,
    [switch]$DryRun
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$exe         = Join-Path $BuildDir "SilentResident.exe"
$maps        = Join-Path $BuildDir "maps"
$launcherExe = Join-Path $PSScriptRoot "..\pc_port\launcher\SilentHillPC_Launcher\bin\Release\SilentResident_Launcher.exe"
$cfgTemplate = Join-Path $PSScriptRoot "..\pc_port\config.cfg"
$assetsDir   = Join-Path $PSScriptRoot "..\pc_port\assets"
$sdlDir      = Join-Path $PSScriptRoot "..\pc_port\sdl"
$angleDir    = Join-Path $PSScriptRoot "..\pc_port\angle"

foreach ($p in $exe, $maps, $launcherExe, $NotesFile) {
    if (-not (Test-Path $p)) { throw "missing $p" }
}
if (-not (Get-Command gh -ErrorAction SilentlyContinue)) { throw "gh CLI not found" }

function Get-Sha256([string]$path) { (Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash.ToLower() }

# Whatever the exe and the map DLLs import, recursively, from the MinGW prefix
# (the same walk release-nightly.ps1 does), then SDL3 + sdl2-compat over it.
function Get-RuntimeFiles {
    $objdump = Join-Path $MingwBin "objdump.exe"
    $out   = [ordered]@{}
    $queue = New-Object System.Collections.Queue
    $queue.Enqueue($exe)
    Get-ChildItem $maps -Filter "*.dll" | ForEach-Object { $queue.Enqueue($_.FullName) }
    while ($queue.Count -gt 0) {
        $pe = $queue.Dequeue()
        foreach ($line in (& $objdump -p $pe)) {
            if ($line -notmatch '^\s*DLL Name:\s*(\S+)') { continue }
            $name = $Matches[1]
            $src  = Join-Path $MingwBin $name
            if ($out.Contains($name.ToLower()) -or -not (Test-Path $src)) { continue }
            $out[$name.ToLower()] = [pscustomobject]@{ RelPath = $name; Source = $src }
            $queue.Enqueue($src)
        }
    }
    foreach ($d in $angleDir, $sdlDir) {
        if (-not (Test-Path $d)) { continue }
        Get-ChildItem $d -File | Where-Object { $_.Extension -in '.dll', '.json' } | ForEach-Object {
            $out[$_.Name.ToLower()] = [pscustomobject]@{ RelPath = $_.Name; Source = $_.FullName }
        }
    }
    return @($out.Values)
}

# v<today>.N, N one past the highest already on the repo for today.
$today = (Get-Date).ToString("yyyy.MM.dd")
$n = 1
$tags = @(gh release list --repo $Repo --limit 100 --json tagName --jq '.[].tagName' 2>$null)
foreach ($t in $tags) {
    if ($t -match "^v$([regex]::Escape($today))\.(\d+)$") { $n = [math]::Max($n, [int]$Matches[1] + 1) }
}
$version = "$today.$n"
$tag     = "v$version"
$zipName = "SilentResident_$tag.zip"
$commit  = (git -C (Join-Path $PSScriptRoot "..") rev-parse HEAD).Trim()

$stage = Join-Path ([IO.Path]::GetTempPath()) "sr-zip-$version"
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force -Path $stage | Out-Null
$zipPath = Join-Path ([IO.Path]::GetTempPath()) $zipName
$manifestPath = Join-Path $stage "..\version.json"

try {
    Copy-Item $exe         (Join-Path $stage "SilentResident.exe") -Force
    Copy-Item $launcherExe (Join-Path $stage "SilentResident_Launcher.exe") -Force
    Copy-Item $cfgTemplate (Join-Path $stage "config.cfg") -Force
    foreach ($r in Get-RuntimeFiles) { Copy-Item $r.Source (Join-Path $stage $r.RelPath) -Force }
    New-Item -ItemType Directory -Force -Path (Join-Path $stage "maps") | Out-Null
    Get-ChildItem $maps -Filter "*.dll" | ForEach-Object { Copy-Item $_.FullName (Join-Path $stage "maps\$($_.Name)") -Force }
    $root = (Resolve-Path $assetsDir).Path
    Get-ChildItem -Recurse -File $root | ForEach-Object {
        $dst = Join-Path $stage $_.FullName.Substring($root.Length).TrimStart('\', '/')
        New-Item -ItemType Directory -Force -Path (Split-Path $dst) | Out-Null
        Copy-Item $_.FullName $dst -Force
    }
    New-Item -ItemType Directory -Force -Path (Join-Path $stage "gamedata\save") | Out-Null
    New-Item -ItemType Directory -Force -Path (Join-Path $stage "gamedata\re1") | Out-Null

    $stageFull = (Resolve-Path $stage).Path
    $files = @()
    Get-ChildItem -Recurse -File $stage | ForEach-Object {
        $rel = $_.FullName.Substring($stageFull.Length).TrimStart('\', '/').Replace('\', '/')
        $files += [ordered]@{ path = $rel; sha256 = (Get-Sha256 $_.FullName) }
    }

    # Entry by entry so names use '/', and empty folders get directory entries.
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    if (Test-Path $zipPath) { Remove-Item -Force $zipPath }
    $fs = New-Object System.IO.FileStream($zipPath, [System.IO.FileMode]::Create)
    try {
        $zip = New-Object System.IO.Compression.ZipArchive($fs, [System.IO.Compression.ZipArchiveMode]::Create)
        try {
            Get-ChildItem -Recurse -File $stage | ForEach-Object {
                $name = $_.FullName.Substring($stageFull.Length).TrimStart('\', '/').Replace('\', '/')
                [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $_.FullName, $name) | Out-Null
            }
            Get-ChildItem -Recurse -Directory $stage | ForEach-Object {
                if (-not (Get-ChildItem -Recurse -File $_.FullName -ErrorAction SilentlyContinue)) {
                    $zip.CreateEntry($_.FullName.Substring($stageFull.Length).TrimStart('\', '/').Replace('\', '/') + '/') | Out-Null
                }
            }
        } finally { $zip.Dispose() }
    } finally { $fs.Dispose() }

    $manifest = [ordered]@{
        version          = $version
        tag              = $tag
        mode             = "zip"
        branch           = $Branch
        build_date       = (Get-Date).ToString("yyyy-MM-dd HH:mm:ss")
        git_commit       = $commit
        launcher_version = ([System.Diagnostics.FileVersionInfo]::GetVersionInfo($launcherExe)).FileVersion
        zip_name         = $zipName
        zip_url          = "https://github.com/$Repo/releases/download/$tag/$zipName"
        files            = $files
    }
    [IO.File]::WriteAllText($manifestPath, ($manifest | ConvertTo-Json -Depth 6))

    $sizeMb = [math]::Round((Get-Item $zipPath).Length / 1MB, 1)
    Write-Host "$tag : $zipName ($sizeMb MB, $($files.Count) files), commit $commit"
    if ($DryRun) {
        Write-Host "[DryRun] nothing published. Zip: $zipPath  Manifest: $manifestPath"
        exit 0
    }

    $flags = @()
    if (-not $Full) { $flags += "--prerelease" }
    gh release create $tag --repo $Repo --target $Branch --title "Silent Resident $version" `
        --notes-file $NotesFile @flags $zipPath $manifestPath
    if ($LASTEXITCODE -ne 0) { throw "gh release create failed (exit $LASTEXITCODE)" }
    Write-Host "Published https://github.com/$Repo/releases/tag/$tag"
}
finally {
    if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
    if (-not $DryRun) { Remove-Item $zipPath, $manifestPath -Force -ErrorAction SilentlyContinue }
}
