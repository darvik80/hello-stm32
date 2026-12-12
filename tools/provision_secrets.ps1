<#
.SYNOPSIS
    Writes the Wi-Fi and Cogitor IoT credentials block to STM32F407 Flash.

.DESCRIPTION
    Builds the 402-byte block described in targets/stm32/src/board/device_secrets.h from the
    PROV_* environment variables (set by the provision_secrets CMake target) and
    programs it at 0x08060000 (Flash Sector 7) with OpenOCD. Sector 7 is erased
    as a whole, so FlashConfig log records restart with it; the firmware image
    itself is not changed. Credential values are never printed.

    Environment variables:
        PROV_WIFI_SSID   required, <= 32 bytes
        PROV_WIFI_PASS   optional, <= 64 bytes
        PROV_IOT_HOST    required, <= 64 bytes
        PROV_IOT_PRODUCT required, <= 64 bytes
        PROV_IOT_DEVICE  required, <= 64 bytes
        PROV_IOT_TOKEN   required, <= 96 bytes
#>
param(
    [string]$ValuesFile = "",
    [string]$OpenOcd   = "",
    [string]$BoardArgs = "-f;interface/stlink.cfg;-f;target/stm32f4x.cfg",
    [string]$OutBin    = "build/secrets.bin",
    [switch]$NoFlash
)

$ErrorActionPreference = 'Stop'

$BlockAddress = 0x08060000
$BlockSize    = 402
$CrcOffset    = 398
$Magic        = 0x31434553   # "SEC1" in memory order
$Version      = 1

# Values come from -ValuesFile (written by CMake, KEY=VALUE per line), falling
# back to the process environment. Lines are matched exactly, so values with
# '=' or quotes are kept as-is.
$ProvValues = @{}
if (-not [string]::IsNullOrEmpty($ValuesFile)) {
    if (-not (Test-Path -LiteralPath $ValuesFile)) { throw "values file not found: $ValuesFile" }
    foreach ($line in Get-Content -LiteralPath $ValuesFile) {
        if ($line -match '^(PROV_[A-Z_]+)=(.*?)\r?$') { $ProvValues[$Matches[1]] = $Matches[2] }
    }
}
function Get-ProvValue([string]$Name) {
    if ($ProvValues.ContainsKey($Name)) { return [string]$ProvValues[$Name] }
    return [Environment]::GetEnvironmentVariable($Name)
}
# Field layout: must match struct Blob in targets/stm32/src/board/device_secrets.h.
$Fields = @(
    @{ Env = 'PROV_WIFI_SSID';   Offset = 8;   Cap = 33; Required = $true  },
    @{ Env = 'PROV_WIFI_PASS';   Offset = 41;  Cap = 65; Required = $false },
    @{ Env = 'PROV_IOT_HOST';    Offset = 106; Cap = 65; Required = $true  },
    @{ Env = 'PROV_IOT_PRODUCT'; Offset = 171; Cap = 65; Required = $true  },
    @{ Env = 'PROV_IOT_DEVICE';  Offset = 236; Cap = 65; Required = $true  },
    @{ Env = 'PROV_IOT_TOKEN';   Offset = 301; Cap = 97; Required = $true  }
)

# CRC-32 (IEEE 802.3, reflected), the same polynomial zlib and device_secrets.cpp use.
function Get-Crc32([byte[]]$Data, [int]$Length) {
    $poly  = [long]3988292384   # 0xEDB88320
    $table = New-Object 'long[]' 256
    for ($n = 0; $n -lt 256; $n++) {
        $c = [long]$n
        for ($k = 0; $k -lt 8; $k++) {
            if (($c -band 1) -ne 0) { $c = $poly -bxor ($c -shr 1) } else { $c = $c -shr 1 }
        }
        $table[$n] = $c
    }
    $crc = [long]4294967295   # 0xFFFFFFFF (decimal: PS reads hex literals >= 0x80000000 as negative Int32)
    for ($i = 0; $i -lt $Length; $i++) {
        $idx = ($crc -bxor [long]$Data[$i]) -band 0xFF
        $crc = $table[$idx] -bxor ($crc -shr 8)
    }
    return ($crc -bxor [long]4294967295) -band [long]4294967295
}

# Standard check value: CRC-32("123456789") = 0xCBF43926.
$check = Get-Crc32 ([Text.Encoding]::ASCII.GetBytes('123456789')) 9
# Expected 0xCBF43926 = 3421780262 (decimal, see note above).
if ($check -ne [long]3421780262) { throw ("CRC-32 self-test failed (got 0x{0:X8})" -f $check) }

$blob = New-Object byte[] $BlockSize
[Array]::Copy([BitConverter]::GetBytes([uint32]$Magic), 0, $blob, 0, 4)
$blob[4] = [byte]$Version

foreach ($f in $Fields) {
    $value = Get-ProvValue $f.Env
    if ([string]::IsNullOrEmpty($value)) {
        if ($f.Required) { throw "$($f.Env) is empty; set it before provisioning" }
        continue
    }
    if ($value -match '[^\x20-\x7E]') { throw "$($f.Env) must be printable ASCII" }
    $bytes = [Text.Encoding]::ASCII.GetBytes($value)
    if ($bytes.Length -gt ($f.Cap - 1)) {
        throw "$($f.Env) is $($bytes.Length) bytes, limit is $($f.Cap - 1)"
    }
    [Array]::Copy($bytes, 0, $blob, $f.Offset, $bytes.Length)
}

$crc = Get-Crc32 $blob $CrcOffset
[Array]::Copy([BitConverter]::GetBytes([uint32]$crc), 0, $blob, $CrcOffset, 4)

$outPath = if ([IO.Path]::IsPathRooted($OutBin)) { [IO.Path]::GetFullPath($OutBin) } else { [IO.Path]::GetFullPath((Join-Path (Get-Location) $OutBin)) }
New-Item -ItemType Directory -Force -Path ([IO.Path]::GetDirectoryName($outPath)) | Out-Null
[IO.File]::WriteAllBytes($outPath, $blob)
Write-Host ("credentials block: {0} bytes, crc32=0x{1:X8}" -f $blob.Length, $crc)
Write-Host "written: $outPath"

if ($NoFlash) { return }
if ([string]::IsNullOrEmpty($OpenOcd)) { throw "OpenOCD path is empty; cannot program Flash" }

Write-Host ("programming Sector 7 at 0x{0:X8} (erases FlashConfig logs too)" -f $BlockAddress)
$ocdArgs = $BoardArgs -split ';' | Where-Object { $_ -ne '' }
$binPath = $outPath -replace '\\', '/'
$command = "program $binPath 0x{0:X8} verify reset exit" -f $BlockAddress
& $OpenOcd @ocdArgs -c $command
if ($LASTEXITCODE -ne 0) { throw "OpenOCD failed (exit $LASTEXITCODE)" }
# The plaintext block is no longer needed once it is in Flash.
Remove-Item -LiteralPath $outPath -Force
Write-Host "credentials provisioned; device reset"
