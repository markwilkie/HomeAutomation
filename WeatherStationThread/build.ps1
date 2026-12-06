# Build WeatherStationThread for one board (only what changed; see
# ..\tools\ESP_BUILDS.md). Same ESP-IDF install as MiniSplit and SpaV2.
#   .\build.ps1                            DevKitC (development)
#   .\build.ps1 -Board firebeetle          FireBeetle 2 ESP32-C6 (deploy)
#   .\build.ps1 -Board firebeetle -Bench   wiring bench test (main/bench_test.c)
#   .\build.ps1 -Board firebeetle -Reach   M4a Thread reachability test (main/reach_test.c)
# Board settings come from sdkconfig.defaults + sdkconfig.defaults.<board>
# (+ sdkconfig.defaults.bench / .reach), then sdkconfig.defaults.secrets
# (gitignored: the Thread dataset) if it exists. sdkconfig is generated from
# them once, so:
#   - switching boards wipes sdkconfig and build\ (a full rebuild);
#   - changing -Bench/-Reach regenerates sdkconfig and reconfigures in
#     place (build\ kept; files that read the changed setting recompile).
# -Jobs caps parallel compiles (default 4; use 2 for unattended builds).
# No ErrorActionPreference=Stop: PS 5.1 turns idf.py's stderr into errors.
param(
    [ValidateSet('devkitc', 'firebeetle')] [string]$Board = 'devkitc',
    [switch]$Bench,
    [switch]$Reach,
    [int]$Jobs = 4
)
if ($Bench -and $Reach) { throw "-Bench and -Reach are separate firmwares: pick one." }
$tools = Join-Path $PSScriptRoot '..\tools'
& "$tools\esp-build.ps1" -ProjectDir $PSScriptRoot -ActivateOnly
$mode = if ($Bench) { 'bench' } elseif ($Reach) { 'reach' } else { $null }
$variant = $Board + $(if ($mode) { "+$mode" } else { '' })
$defaults = "sdkconfig.defaults;sdkconfig.defaults.$Board" + $(if ($mode) { ";sdkconfig.defaults.$mode" } else { '' })
if (Test-Path (Join-Path $PSScriptRoot 'sdkconfig.defaults.secrets')) { $defaults += ';sdkconfig.defaults.secrets' }
else { Write-Warning "No sdkconfig.defaults.secrets: the firmware won't know the Thread network (PLAN.md M4a)." }
Push-Location $PSScriptRoot
try {
    $boardStamp = 'build\board.txt'; $variantStamp = 'build\variant.txt'
    $builtBoard = if (Test-Path $boardStamp) { (Get-Content $boardStamp -Raw).Trim() } else { $null }
    $builtVariant = if (Test-Path $variantStamp) { (Get-Content $variantStamp -Raw).Trim() } else { $builtBoard }
    if ($builtBoard -and $builtBoard -ne $Board) {
        Write-Host "Switching from $builtBoard to $Board`: removing sdkconfig and build\"
        Remove-Item -Recurse -Force build
        Remove-Item -Force sdkconfig -ErrorAction SilentlyContinue
    }
    if (-not (Test-Path build\build.ninja)) {
        Remove-Item -Force sdkconfig -ErrorAction SilentlyContinue
        idf.py -D "SDKCONFIG_DEFAULTS=$defaults" set-target esp32c6
        if ($LASTEXITCODE -ne 0) { throw "set-target failed ($LASTEXITCODE)" }
    } elseif ($builtVariant -ne $variant) {
        Write-Host "Switching from $builtVariant to $variant`: regenerating sdkconfig"
        Remove-Item -Force sdkconfig -ErrorAction SilentlyContinue
        idf.py -D "SDKCONFIG_DEFAULTS=$defaults" reconfigure
        if ($LASTEXITCODE -ne 0) { throw "reconfigure failed ($LASTEXITCODE)" }
    }
    Set-Content -Path $boardStamp -Value $Board -Encoding ascii
    Set-Content -Path $variantStamp -Value $variant -Encoding ascii
} finally {
    Pop-Location
}
& "$tools\esp-build.ps1" -ProjectDir $PSScriptRoot -Jobs $Jobs
