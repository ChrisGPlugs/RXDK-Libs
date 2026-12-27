#Requires -Version 5.1
<#
.SYNOPSIS
    Fail if libxonline is built with an XOnline constant that differs from the one titles see.
.DESCRIPTION
    libxonline compiles against its private header (libs\libxnet\inc\xonlinep.h), titles against
    shared\include\xonline.h. A constant both define must have the same value, or the library
    reports one error while the title reads another: xonlinep.h once said 0x80151001 for
    XONLINE_E_LOGON_NO_NETWORK_CONNECTION, which titles know as "cannot access the service".

    Every #define of an XONLINE* name in the library's headers is compared, including a second
    definition that overrides an earlier one. The library's internal logon failures
    (0x801519xx) must also stay out of the public header. build.ps1 runs this after building.
.EXAMPLE
    .\scripts\check-xonline-constants.ps1
#>
[CmdletBinding()]
param(
    [string]$Root
)

$ErrorActionPreference = 'Stop'
# Set here: Windows PowerShell leaves $PSScriptRoot empty in a parameter default under -File.
if (-not $Root) { $Root = Split-Path -Parent $PSScriptRoot }

# Every '#define XONLINE... <number>' in a header, casts and _HRESULT_TYPEDEF_ included.
function Get-XOnlineDefines([string]$path) {
    $line = 0
    foreach ($text in [System.IO.File]::ReadAllLines($path)) {
        $line++
        if ($text -notmatch '^\s*#\s*define\s+(XONLINE\w*)\s+(.+?)\s*(//.*)?$') { continue }
        $name = $Matches[1]
        $value = $Matches[2].TrimEnd(';')
        if ($value -notmatch '^(\(|\s|_HRESULT_TYPEDEF_|\(\w+\))*(0x[0-9A-Fa-f]+|\d+)[uUlL]*[\s\)]*$') { continue }
        $number = $Matches[2]
        $radix = 10
        if ($number -like '0x*') { $radix = 16 }
        [pscustomobject]@{
            Name  = $name
            Value = [Convert]::ToUInt32($number, $radix)
            Where = '{0}:{1}' -f (Split-Path -Leaf $path), $line
        }
    }
}

$public = @{}
foreach ($d in Get-XOnlineDefines (Join-Path $Root 'shared\include\xonline.h')) { $public[$d.Name] = $d }
if ($public.Count -lt 100) { throw "check-xonline-constants: read only $($public.Count) public constants" }

$headers = @(Get-Item (Join-Path $Root 'libs\libxnet\inc\xonlinep.h'))
$headers += @(Get-ChildItem (Join-Path $Root 'libs\libxonline') -Recurse -Filter *.h)

$bad = @()
$compared = 0
foreach ($header in $headers) {
    foreach ($d in Get-XOnlineDefines $header.FullName) {
        if (-not $public.ContainsKey($d.Name)) { continue }
        $compared++
        if ($public[$d.Name].Value -ne $d.Value) {
            $bad += '{0} {1}: 0x{2:X8}, but {3} has 0x{4:X8}' -f `
                $d.Where, $d.Name, $d.Value, $public[$d.Name].Where, $public[$d.Name].Value
        }
    }
}
foreach ($d in $public.Values) {
    if (($d.Value -band [uint32]'0xFFFFFF00') -eq [uint32]'0x80151900') {
        $bad += '{0} {1}: public codes must not use the internal 0x801519xx range' -f $d.Where, $d.Name
    }
}
if ($compared -lt 100) { throw "check-xonline-constants: compared only $compared constants" }

if ($bad.Count) {
    Write-Host 'check-xonline-constants: libxonline and xonline.h disagree.' -ForegroundColor Red
    $bad | Sort-Object | ForEach-Object { Write-Host "  $_" }
    exit 1
}
Write-Host ("OK  check-xonline-constants  {0} constants" -f $compared) -ForegroundColor Green
exit 0
