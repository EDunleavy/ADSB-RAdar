param(
  [Parameter(Mandatory = $true)]
  [ValidatePattern('^[0-9]{4}\.[0-9]{2}\.[0-9]{2}\.[0-9]+$')]
  [string]$Version,

  [string]$ArduinoCli = "$env:LOCALAPPDATA\Programs\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe",
  [string]$Libraries = "$env:USERPROFILE\OneDrive\Documentos\Arduino\libraries"
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$sourcePath = Join-Path $repoRoot 'firmware\ADSB_ST7796_Prototype.ino'
$binaryPath = Join-Path $repoRoot 'ADSBRadarGift.bin'
$manifestPath = Join-Path $repoRoot 'manifest.json'
$firmwareUrl = 'https://raw.githubusercontent.com/EDunleavy/ADSB-RAdar/main/ADSBRadarGift.bin'
$secret = $env:ADSB_OTA_SECRET

if (-not (Test-Path -LiteralPath $ArduinoCli)) {
  throw "Arduino CLI was not found at: $ArduinoCli"
}

if (-not (Test-Path -LiteralPath $sourcePath)) {
  throw "Firmware source was not found at: $sourcePath"
}

if ([string]::IsNullOrWhiteSpace($secret)) {
  throw 'Set the ADSB_OTA_SECRET environment variable before publishing.'
}

$source = Get-Content -LiteralPath $sourcePath -Raw
$source = [regex]::Replace(
  $source,
  'const char \*FIRMWARE_VERSION = "[^"]+";',
  "const char *FIRMWARE_VERSION = `"$Version`";"
)

$publicSource = [regex]::Replace(
  $source,
  'const char \*REMOTE_OTA_SECRET = "[^"]*";',
  'const char *REMOTE_OTA_SECRET = "REPLACE_WITH_PRIVATE_OTA_SECRET";'
)

$buildSource = [regex]::Replace(
  $source,
  'const char \*REMOTE_OTA_SECRET = "[^"]*";',
  "const char *REMOTE_OTA_SECRET = `"$secret`";"
)

$tempRoot = Join-Path $env:TEMP ("adsb-radar-release-" + [guid]::NewGuid().ToString('N'))
$tempSketch = Join-Path $tempRoot 'ADSB_ST7796_Prototype'
$outputDir = Join-Path $tempRoot 'output'

New-Item -ItemType Directory -Path $tempSketch -Force | Out-Null
New-Item -ItemType Directory -Path $outputDir -Force | Out-Null

$tempSketchFile = Join-Path $tempSketch 'ADSB_ST7796_Prototype.ino'
Set-Content -LiteralPath $tempSketchFile -Value $buildSource -Encoding utf8

try {
  & $ArduinoCli compile `
    --fqbn 'esp32:esp32:esp32' `
    --libraries $Libraries `
    --output-dir $outputDir `
    $tempSketch

  if ($LASTEXITCODE -ne 0) {
    throw "Arduino compilation failed with exit code $LASTEXITCODE."
  }

  $compiledBinary = Get-ChildItem -LiteralPath $outputDir -Filter '*.ino.bin' -File |
    Where-Object { $_.Name -notmatch 'bootloader|partitions|merged' } |
    Select-Object -First 1

  if (-not $compiledBinary) {
    throw 'The compiled application binary was not found.'
  }

  Copy-Item -LiteralPath $compiledBinary.FullName -Destination $binaryPath -Force

  $md5 = (Get-FileHash -LiteralPath $binaryPath -Algorithm MD5).Hash.ToLowerInvariant()
  $message = "$Version|$firmwareUrl|$md5"
  $hmac = [System.Security.Cryptography.HMACSHA256]::new(
    [System.Text.Encoding]::UTF8.GetBytes($secret)
  )
  $signature = ([System.BitConverter]::ToString(
    $hmac.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($message))
  )).Replace('-', '').ToLowerInvariant()

  $manifest = [ordered]@{
    enabled = $true
    version = $Version
    url = $firmwareUrl
    md5 = $md5
    signature = $signature
  }

  Set-Content -LiteralPath $manifestPath -Value ($manifest | ConvertTo-Json) -Encoding utf8
  Set-Content -LiteralPath $sourcePath -Value $publicSource -Encoding utf8

  Write-Host ''
  Write-Host "Release $Version is ready."
  Write-Host "Binary:   $binaryPath"
  Write-Host "Manifest: $manifestPath"
  Write-Host ''
  Write-Host 'Review the files, then commit and push them to GitHub.'
}
finally {
  if (Test-Path -LiteralPath $tempRoot) {
    Remove-Item -LiteralPath $tempRoot -Recurse -Force
  }
}
