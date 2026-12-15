<#
.SYNOPSIS
    Build and preflight the EyeCare Flash-Encrypted (Development or Release) OTA image without flashing hardware.

.DESCRIPTION
    Uses a separate build directory and an ignored, generated Kconfig overlay.
    Default mode builds Flash Encryption (Release) + Dual-slot OTA (no Secure Boot V2).
    Pass -DevEnc to build the Development Flash Encryption test image for OTA/readout testing.
    Pass -WithSecureBoot to additionally enable Secure Boot V2 RSA-3072 signing.
    This script never invokes `flash` and never writes eFuse.
#>
[CmdletBinding()]
param(
    [switch]$DevEnc,
    [switch]$WithSecureBoot,
    [switch]$WithProductionLock,
    [string]$OtaCommand = "",
    [string]$BuildDir = "",
    [string]$Sdkconfig = "",
    [string]$UnlockKey = (Join-Path $env:USERPROFILE ".ssh\260604-Embed_EyeCare_ESP32S3_320x320"),
    [string]$SecureBootKey = (Join-Path $env:USERPROFILE ".ssh\260604-Embed_EyeCare_ESP32S3_320x320_secure_boot_rsa3072.pem"),
    [switch]$Clean,
    [switch]$SkipPreflight
)

$ErrorActionPreference = "Stop"
$projectRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if ($DevEnc -and $WithProductionLock) {
    throw "Invalid flags: -DevEnc cannot be combined with -WithProductionLock."
}
if (-not $BuildDir) {
    $BuildDir = if ($DevEnc) { "build-enc-dev" } else { "build-production" }
}
if (-not $Sdkconfig) {
    $Sdkconfig = if ($DevEnc) { "sdkconfig.enc_dev" } else { "sdkconfig.production" }
}
$buildPath = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $projectRoot $BuildDir }
$localDefaults = Join-Path $buildPath "sdkconfig.local.defaults"
$sdkconfigForBuild = Join-Path $buildPath ([IO.Path]::GetFileName($Sdkconfig))
$mediaPacker = Join-Path $projectRoot "tools\linux\flash_media_pack.py"
$storageImage = Join-Path $buildPath "storage.bin"
$sdCardImage = Join-Path $projectRoot "Public\flash\SDCard.jpg"
Set-Location -LiteralPath $projectRoot

if ($WithProductionLock -and -not (Test-Path -LiteralPath $UnlockKey -PathType Leaf)) {
    throw "Unlock private key not found: $UnlockKey"
}
if ($WithSecureBoot -and -not (Test-Path -LiteralPath $SecureBootKey -PathType Leaf)) {
    throw "Secure Boot RSA private key not found: $SecureBootKey"
}

if ($Clean -and (Test-Path -LiteralPath $buildPath -PathType Container)) {
    Write-Host "Cleaning build directory: $buildPath"
    & idf.py -B $BuildDir fullclean
    if ($LASTEXITCODE -ne 0) {
        throw "Build cleanup failed with exit code $LASTEXITCODE"
    }
}

New-Item -ItemType Directory -Path $buildPath -Force | Out-Null

$overlayLines = @(
    'CONFIG_EFUSE_CUSTOM_TABLE=y',
    'CONFIG_EFUSE_CUSTOM_TABLE_FILENAME="main/esp_efuse_custom_table.csv"',
    'CONFIG_PARTITION_TABLE_OFFSET=0x10000',
    'CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y',
    'CONFIG_SECURE_FLASH_ENC_ENABLED=y',
    'CONFIG_SECURE_FLASH_ENCRYPTION_AES256=y',
    'CONFIG_NVS_ENCRYPTION=y',
    'CONFIG_NVS_SEC_KEY_PROTECT_USING_FLASH_ENC=y'
)

if ($DevEnc) {
    $overlayLines += 'CONFIG_SECURE_FLASH_ENCRYPTION_MODE_DEVELOPMENT=y'
    $overlayLines += '# CONFIG_SECURE_FLASH_ENCRYPTION_MODE_RELEASE is not set'
} else {
    $overlayLines += 'CONFIG_SECURE_FLASH_ENCRYPTION_MODE_RELEASE=y'
    $overlayLines += 'CONFIG_SECURE_ENABLE_SECURE_ROM_DL_MODE=y'
}

if ($WithProductionLock) {
    $overlayLines += 'CONFIG_EYECARE_PRODUCTION_LOCK=y'
} else {
    $overlayLines += '# CONFIG_EYECARE_PRODUCTION_LOCK is not set'
}

if ($WithSecureBoot) {
    $secureBootKeyForKconfig = $SecureBootKey.Replace("\", "/").Replace('"', '\"')
    $overlayLines += 'CONFIG_SECURE_BOOT=y'
    $overlayLines += 'CONFIG_SECURE_BOOT_V2_ENABLED=y'
    $overlayLines += 'CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME=y'
    $overlayLines += 'CONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES=y'
    $overlayLines += "CONFIG_SECURE_BOOT_SIGNING_KEY=`"$secureBootKeyForKconfig`""
} else {
    $overlayLines += '# CONFIG_SECURE_BOOT is not set'
    $overlayLines += '# CONFIG_SECURE_BOOT_V2_ENABLED is not set'
}

if ($OtaCommand) {
    $escapedOtaCmd = $OtaCommand.Replace("\", "\\").Replace('"', '\"')
    $overlayLines += "CONFIG_EYECARE_OTA_TRIGGER_CMD=`"$escapedOtaCmd`""
}

# Remove stale sdkconfig so flag switches (e.g. toggling -WithProductionLock/-WithSecureBoot/-OtaCommand)
# always regenerate cleanly from defaults + local overlay.
if (Test-Path -LiteralPath $sdkconfigForBuild -PathType Leaf) {
    Remove-Item -LiteralPath $sdkconfigForBuild -Force
}

[IO.File]::WriteAllText(
    $localDefaults,
    ($overlayLines -join "`n") + "`n",
    ([System.Text.UTF8Encoding]::new($false))
)

$baseOverlay = if ($DevEnc) { "sdkconfig.enc_dev.defaults" } else { "sdkconfig.production.defaults" }
$defaults = @(
    (Join-Path $projectRoot "sdkconfig.defaults"),
    (Join-Path $projectRoot $baseOverlay),
    $localDefaults
) | ForEach-Object { $_.Replace("\", "/") }
$defaultsValue = $defaults -join ";"

$modeLabel = if ($DevEnc) { "Development Flash Encryption (OTA test)" } else { "Release Flash Encryption (Production)" }
Write-Host "[1/3] Building $modeLabel in $buildPath"
& idf.py -B $BuildDir -D "SDKCONFIG=$sdkconfigForBuild" -D "SDKCONFIG_DEFAULTS=$defaultsValue" build
if ($LASTEXITCODE -ne 0) {
    throw "Build failed with exit code $LASTEXITCODE"
}

if (-not (Test-Path -LiteralPath $mediaPacker -PathType Leaf)) {
    throw "Flash media packer not found: $mediaPacker"
}
if (-not (Test-Path -LiteralPath $sdCardImage -PathType Leaf)) {
    throw "Fallback image not found: $sdCardImage"
}

# storage partition size = 1M = 1048576 bytes (plain image storage; skips slow bootloader in-place encryption)
Write-Host "[2/3] Building storage media payload (1M max): $storageImage"
& python $mediaPacker $storageImage $sdCardImage --max-size 1048576
if ($LASTEXITCODE -ne 0) {
    throw "Storage media build failed with exit code $LASTEXITCODE"
}

if (-not $SkipPreflight) {
    Write-Host "[3/3] Running read-only preflight"
    $preflightArgs = @(
        (Join-Path $projectRoot "tools/security/production_preflight.py"),
        "--project", $projectRoot,
        "--build-dir", $BuildDir,
        "--sdkconfig", $sdkconfigForBuild,
        "--mode", $(if ($DevEnc) { "dev" } else { "release" })
    )
    if ($WithProductionLock) {
        $preflightArgs += @("--require-unlock", "--unlock-key", $UnlockKey)
    }
    if ($WithSecureBoot) {
        $preflightArgs += @("--require-secure-boot", "--secure-boot-key", $SecureBootKey)
    }
    & python @preflightArgs
    if ($LASTEXITCODE -ne 0) {
        throw "Preflight failed with exit code $LASTEXITCODE"
    }
}

Write-Host "Build ready ($modeLabel). No device was flashed and no eFuse was changed."
Write-Host ""
Write-Host "One-shot factory flash command (includes 0x620000 storage.bin):"
Write-Host "  python -m esptool --chip esp32s3 -p COMx -b 460800 --before default_reset --after hard_reset write_flash --flash_mode dio --flash_size 16MB --flash_freq 80m 0x0 $BuildDir\bootloader\bootloader.bin 0x10000 $BuildDir\partition_table\partition-table.bin 0x17000 $BuildDir\ota_data_initial.bin 0x20000 $BuildDir\template-app.bin 0x620000 $BuildDir\storage.bin"
