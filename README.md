# ADS-B Radar Firmware Updates

This repository hosts source and remote firmware updates for the ESP32 ADS-B radar using the 3.5-inch ST7796 display and KY-040 rotary encoder.

## On-Device Settings

Choose `SETTINGS` on the main selection screen with the rotary encoder. The menu stores brightness, United/Southwest/Delta/American/other airline colors, traffic refresh rate, and airport-marker visibility in ESP32 nonvolatile memory so they survive restarts and firmware updates.

## Repository Files

- `firmware/ADSB_ST7796_Prototype.ino`: public source with the private OTA key removed.
- `ADSBRadarGift.bin`: application firmware downloaded by the ESP32.
- `manifest.json`: version, download URL, MD5, and HMAC signature checked by the ESP32.
- `tools/Publish-Update.ps1`: builds and signs a future release locally.

## One-Time Board Setup

The board must be uploaded once over USB with the private bootstrap sketch:

`ADSB_ST7796_Prototype/ADSB_ST7796_Prototype.ino`

That private local sketch has remote OTA enabled and contains the signing key. Do not upload the private key to a public repository.

After this USB upload, the ESP32 checks `manifest.json` at startup and approximately every six hours. When it sees a different valid version, it displays the update confirmation screen.

## Publish A Future Update

1. Edit `firmware/ADSB_ST7796_Prototype.ino`.
2. Open PowerShell in this repository.
3. Set the same private signing key used by the board:

```powershell
$env:ADSB_OTA_SECRET = 'your-private-key'
```

4. Build a version newer than the one currently installed:

```powershell
.\tools\Publish-Update.ps1 -Version '2026.12.22.1'
```

5. Review `ADSBRadarGift.bin`, `manifest.json`, and the source changes.
6. Commit and push those files to the `main` branch.

The version must change for the board to offer the update.

## Manifest Signature

The device verifies:

```text
HMAC-SHA256(secret, version|url|md5)
```

Do not replace the signing key on only one side. The key in the firmware and the key used by `Publish-Update.ps1` must match.
