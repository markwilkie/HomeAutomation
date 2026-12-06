# Flash WeatherStationThread, refusing any board but the expected one (MAC
# check in ..\tools\flash-esp32.ps1: several ESP32-C6 boards share this PC's
# USB ports with the same VID:PID). Build first with .\build.ps1 -Board <same>
# (add -Bench for the wiring bench test); this flashes what build\ holds and
# rebuilds only if a source file changed. See ..\tools\ESP_BUILDS.md.
#   .\flash.ps1                         DevKitC
#   .\flash.ps1 -Board firebeetle       FireBeetle
#   .\flash.ps1 -Board firebeetle -Rollback   put back the previous image (no build)
# Every flash is archived per board in %LOCALAPPDATA%\fw-archive\<MAC>\; a
# board's first flash reads its whole flash back first (~90 s).
# DevKitC: plug in the port labelled USB (native USB-Serial-JTAG) -- the MAC
# check only sees that one; the UART port is for the console.
# A board's MAC goes in $Macs once known (the boot log prints it, or
# `python -m esptool --chip esp32c6 -p COMx read_mac`); -Mac overrides.
param(
    [ValidateSet('devkitc', 'firebeetle')] [string]$Board = 'devkitc',
    [string]$Mac,
    [string]$Port,
    [int]$Jobs = 4,
    [switch]$NoBuild,
    [switch]$Rollback,
    [string]$FromArchive
)
$Macs = @{
    devkitc    = 'ac:eb:e6:d2:94:0c'   # DevKitC-1-N8, read 2026-11-25
    firebeetle = '10:bd:a3:a2:02:f0'   # FireBeetle 2 C6, USB serial number, 2026-12-05
}
if (-not $Mac) { $Mac = $Macs[$Board] }
if (-not $Mac) { throw "No MAC recorded for $Board in flash.ps1: pass -Mac once, then record it." }
if (-not ($Rollback -or $FromArchive)) {
    $stamp = Join-Path $PSScriptRoot 'build\board.txt'
    $built = if (Test-Path $stamp) { (Get-Content $stamp -Raw).Trim() } else { $null }
    if ($built -ne $Board) { throw "build\ is for '$built', not $Board. Run .\build.ps1 -Board $Board first." }
}
& "$PSScriptRoot\..\tools\flash-esp32.ps1" -ProjectDir $PSScriptRoot `
    -ExpectedMac $Mac `
    -Port $Port -Jobs $Jobs -NoBuild:$NoBuild -Rollback:$Rollback -FromArchive $FromArchive
