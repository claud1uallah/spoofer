param(
    [string]$Sys,
    [string]$Out
)

if (-not $Sys) { $Sys = Join-Path $PSScriptRoot 'driver\x64\Release\HwidSpoofer.sys' }
if (-not $Out) { $Out = Join-Path $PSScriptRoot 'usermode\driver_blob.h' }

$lines = New-Object System.Collections.Generic.List[string]
$lines.Add('#pragma once')
$lines.Add('#include <cstddef>')
$lines.Add('')

if (Test-Path -LiteralPath $Sys) {
    $bytes = [IO.File]::ReadAllBytes($Sys)
    $lines.Add("// Embedded from $Sys at build time.")
    $lines.Add('static const unsigned char g_driverSys[] = {')
    for ($i = 0; $i -lt $bytes.Length; $i += 16) {
        $end = [Math]::Min($i + 15, $bytes.Length - 1)
        $chunk = for ($j = $i; $j -le $end; $j++) { '0x{0:X2}' -f $bytes[$j] }
        $lines.Add('    ' + ($chunk -join ', ') + ',')
    }
    $lines.Add('};')
    $lines.Add("static size_t g_driverSysSize = $($bytes.Length);")
    "embedded $($bytes.Length) bytes"
} else {
    $lines.Add('// Driver not built on this machine. Build with the WDK to embed it.')
    $lines.Add('static const unsigned char g_driverSys[] = { 0 };')
    $lines.Add('static size_t g_driverSysSize = 0;')
    "driver missing - generated empty blob"
}

[IO.File]::WriteAllLines($Out, $lines)
