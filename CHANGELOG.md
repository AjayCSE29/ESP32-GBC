# Changelog

All notable changes to ESP32-GBC are documented here.

## [0.1.0] - 2026-12-08

First ESP32-GBC release. Derived from ESP32-DMG v1.0.0 and ported from the
DMG-only Peanut-GB core to Walnut-CGB so Game Boy Color games run in colour.

### Added

- **Walnut-CGB core** with full Game Boy Color support: dual-bank VRAM
  (16 KiB), 8-bank WRAM (32 KiB), CGB palettes, double-speed CPU and
  HDMA/GDMA. The vendored header is the ESP32-tuned copy used by CYDboy.
- **CGB rendering path**: the LCD callback uses the core's per-scanline RGB565
  `fixPalette` for CGB and a four-shade palette for DMG.
- **2 MiB ROM partition**: `game` is now `0x210000` bytes, exposing exactly
  2,097,152 bytes of ROM storage (Pokémon Gold/Silver/Crystal class).
- **Dynamic cartridge RAM**: sized from the cartridge header (0/2/8/32/64/128
  KiB), allocated from the heap instead of a fixed 32 KiB buffer.
- **Frame pacing** (~59.73 Hz) and a compile-time `GBC_FRAME_SKIP` knob.
- **Configurable ST7735 SPI clock** (`TFT_SPI_HZ`, default 40 MHz) to cut
  scanline push time.
- Walnut-CGB mode, cartridge RAM and allocation diagnostics in the serial log.

### Performance

- Builds use `-O3 -fomit-frame-pointer -finline-functions` (the ESP32 core
  default is `-Os`).
- Measured on an ESP32-D0WD-V3 with the 40 MHz SPI clock: Pokémon Gold (CGB)
  ~30-40 FPS and Pokémon Red (DMG) ~32-38 FPS. Saves write and reload across a
  power cycle.

### Changed

- 32-bit aligned ROM read callbacks (`romRead16`/`romRead32`) over the
  memory-mapped `game` partition, with alignment-safe byte fallbacks.
- Build now requires `-fno-strict-aliasing` for the Walnut DMA fast paths.
- Wi-Fi SSID is `ESP32-GBC`, NVS namespace is `esp32gbc`, password override
  define is `ESP32_GBC_AP_PASSWORD`. The AP is open by default; build with
  `-DWIFI_AP_OPEN=0` for WPA2.
- Partition layout moved to `app0=0x10000/0x190000`, `game=0x1A0000`,
  `spiffs=0x3B0000`. A full reflash is required when coming from ESP32-DMG.
- Removed the legacy SPIFFS `/game.gb` copy path; ROMs are always written to
  the raw partition by `tools/flash_rom.py`.

### Retained from ESP32-DMG v1.0.0

- Memory-mapped ROM storage with a metadata validity marker.
- Recoverable per-ROM transactional saves (`.tmp`/`.bak`/`.sav`).
- SPIFFS is only formatted when genuinely blank; no destructive compaction.
- SoftAP controller with strict WebSocket validation. The AP is open by
  default; WPA2 with a per-device NVS password is available with
  `-DWIFI_AP_OPEN=0`.
- 160x128 ST7735 display with an 8/8 scanline crop.

### Limitations

- No audio/APU, physical buttons, save states, link cable, or OTA.
- No CGB boot animation.
- RTC ticks during a session but is not persisted across reboots.
- 32 KiB cartridge RAM saves are guaranteed; 128 KiB games usually run without
  persistence because the SPIFFS transactional budget is 256 KiB.
- Walnut-CGB accuracy limits; invalid-checksum ROM hacks are rejected.
