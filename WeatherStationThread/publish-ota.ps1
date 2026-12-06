# Publish the station image in build\ for OTA: copies it to the dashboard's
# nginx on wyse (/mnt/data/appdata/dashboard/html/firmware/weatherstation/,
# served at http://[wyse]:8085/firmware/weatherstation/) and writes the
# manifest the station polls (main/ota.h). The manifest goes last, so a
# station never sees a manifest for a half-copied image.
#
# Copying with scp is fine: the git-only rule for wyse covers source and
# config, and images are build output (Mark, 2026-12-06).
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
# Trigger (PLAN.md M4c): set HA's "Weather station OTA version" helper; HA's
# automation puts it in the retained settings message and the station
# updates at its next report. The HA token stays on wyse (read there, as
# homeassistant-config/deploy.sh does).
$set = 'T=$(sed -n "s/^HA_TOKEN=//p" /mnt/data/appdata/homeassistant/.env); ' +
       'curl -sf -o /dev/null -w "HA helper set (HTTP %{http_code})\n" -X POST -H "Authorization: Bearer $T" ' +
       '-H "Content-Type: application/json" -d ''{"entity_id":"input_text.weather_station_ota_version","value":"' + $ver + '"}'' ' +
       'http://localhost:8123/api/services/input_text/set_value'
# Sent base64-encoded: Windows PowerShell 5.1 mangles quotes in native
# arguments and prefixes piped stdin with a BOM (which once made bash echo
# the token line). Base64 has neither problem.
$b64 = [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($set))
ssh $Host_ "echo $b64 | base64 -d | bash"
if ($LASTEXITCODE -ne 0) { Write-Warning "Couldn't set the HA helper; the station still finds the image at its next backstop check (after a Thread join, or daily)." }
Write-Host "Published $name ($($bin.Length) bytes, sha256 $sha). The station installs it at its next report."
