# Publish the station image in build\ for OTA: copies it to the dashboard's
# nginx on wyse (/mnt/data/appdata/dashboard/html/firmware/weatherstation/,
# served at http://[wyse]:8085/firmware/weatherstation/) and writes the
# manifest the station polls (main/ota.h). The manifest goes last, so a
# station never sees a manifest for a half-copied image.
#
# NOT RUN YET (2026-12-05): copying files to wyse goes against "deploy to wyse
# via GitHub only"; firmware images are build output, not repo files, so this
# needs Mark's OK first (PLAN.md "Still open").
#   .\build.ps1 -Board firebeetle     (bump version.txt first: the station
#   .\publish-ota.ps1                  updates when the version differs)
param(
    [string]$Host_ = 'mwilkie@192.168.15.30',
    [string]$Dir = '/mnt/data/appdata/dashboard/html/firmware/weatherstation'
)
$ErrorActionPreference = 'Stop'
$build = Join-Path $PSScriptRoot 'build'
if ((Get-Content (Join-Path $build 'variant.txt') -Raw).Trim() -ne 'firebeetle') {
    throw "build\ isn't the plain FireBeetle station build (variant.txt). Run .\build.ps1 -Board firebeetle."
}
$desc = Get-Content (Join-Path $build 'project_description.json') -Raw | ConvertFrom-Json
$bin = Get-Item (Join-Path $build $desc.app_bin)
$ver = $desc.project_version
$sha = (Get-FileHash $bin.FullName -Algorithm SHA256).Hash.ToLower()
$name = "weatherstation-$ver.bin"
$manifest = @{ version = $ver; path = "/firmware/weatherstation/$name"; size = $bin.Length; sha256 = $sha } |
    ConvertTo-Json -Compress
$tmp = Join-Path $env:TEMP 'ws-manifest.json'
[IO.File]::WriteAllText($tmp, $manifest)

ssh $Host_ "mkdir -p '$Dir'"
scp $bin.FullName "${Host_}:$Dir/$name"
scp $tmp "${Host_}:$Dir/manifest.json.new"
ssh $Host_ "mv '$Dir/manifest.json.new' '$Dir/manifest.json' && ls -l '$Dir'"
Write-Host "Published $name ($($bin.Length) bytes, sha256 $sha). Stations pick it up at their next OTA check."
