# Build WeatherStationThread for one board (only what changed; see
# ..\tools\ESP_BUILDS.md). Same ESP-IDF install as MiniSplit and SpaV2.
#   .\build.ps1                            DevKitC (development)
#   .\build.ps1 -Board firebeetle          FireBeetle 2 ESP32-C6 (deploy)
#   .\build.ps1 -Board firebeetle -Bench   wiring bench test (main/bench_test.c)
# Board settings come from sdkconfig.defaults + sdkconfig.defaults.<board>
# (+ sdkconfig.defaults.bench). sdkconfig is generated from them once, so:
#   - switching boards wipes sdkconfig and build\ (a full rebuild);
#   - turning -Bench on or off regenerates sdkconfig and reconfigures in
#     place (build\ kept; files that read the changed setting recompile).
# -Jobs caps parallel compiles (default 4; use 2 for unattended builds).
# No ErrorActionPreference=Stop: PS 5.1 turns idf.py's stderr into errors.
param(
    [ValidateSet('devkitc', 'firebeetle')] [string]$Board = 'devkitc',
    [switch]$Bench,
    [int]$Jobs = 4
)
$tools = Join-Path $PSScriptRoot '..\tools'
& "$tools\esp-build.ps1" -ProjectDir $PSScriptRoot -ActivateOnly
$variant = $Board + $(if ($Bench) { '+bench' } else { '' })
$defaults = "sdkconfig.defaults;sdkconfig.defaults.$Board" + $(if ($Bench) { ';sdkconfig.defaults.bench' } else { '' })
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
