# ADS-B Radar Updates

This repo hosts the remote firmware update files for the ESP32 ADS-B radar.

Files:

- `ADSBRadarGift.bin`: compiled ESP32 firmware.
- `manifest.json`: update instructions checked by the device.

Manifest signature format:

```text
HMAC-SHA256(secret, version|url|md5)
```

When making a future update:

1. Bump `FIRMWARE_VERSION` in the Arduino sketch.
2. Compile with `Sketch > Export Compiled Binary` or Arduino CLI.
3. Replace `ADSBRadarGift.bin` in this repo.
4. Calculate the new MD5 of `ADSBRadarGift.bin`.
5. Update `manifest.json` with the new version, URL, MD5, and HMAC signature.
6. Commit and push.

The ESP32 checks this manifest on boot and then about every 6 hours while online.
