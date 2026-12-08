# Flashing ESP32-GBC

This guide covers firmware and ROM flashing for ESP32-WROOM-32 boards with
4 MB flash.

## Partition layout

From `ESP32_GBC/partitions.csv`:

| Name | Type | Offset | Size |
|---|---|---|---|
| nvs | data | 0x9000 | 0x5000 |
| otadata | data | 0xE000 | 0x2000 |
| app0 | app | 0x10000 | 0x190000 |
| game | data | 0x1A0000 | 0x210000 |
| spiffs | data | 0x3B0000 | 0x40000 |
| coredump | data | 0x3F0000 | 0x10000 |

- Application: `0x10000`
- Bootloader: `0x1000`
- Partition table: `0x8000`
- `boot_app0`: `0xE000`
- ROM metadata: `0x1A0000`
- ROM data inside `game`: `0x1B0000` (`0x1A0000 + 0x10000`)
- Maximum ROM size: `0x200000` bytes (exactly 2 MiB)

## Fresh firmware install (merged image)

```bash
esptool --chip esp32 --port /dev/ttyUSB0 erase-flash
esptool --chip esp32 --port /dev/ttyUSB0 write-flash 0x0 \
  ESP32_GBC-v0.1.0-merged.bin
```

On esptool v4 use `write_flash`. The merged image is exactly 4,194,304 bytes.
The `game` and `spiffs` regions are erased 0xFF. There is no ROM or save data in
the image.

## Upgrading from ESP32-DMG

The partition layout changed from ESP32-DMG v1.0.0 (`game=0x150000`,
`spiffs=0x290000`). There is no application-only upgrade path that keeps the
old ROM and saves in place. Back up anything you need, then erase and flash the
merged ESP32-GBC image and re-flash your ROM.

## ROM flashing

```bash
python3 tools/flash_rom.py --port /dev/ttyUSB0 /path/to/game.gbc
```

The utility:

1. Parses `ESP32_GBC/partitions.csv` (or `--partitions`).
2. Fails if `game` is missing or the table is malformed/overlapping.
3. Rejects ROMs larger than `game size - 0x10000` (2 MiB here).
4. Validates the Game Boy header (logo and checksum).
5. Erases the whole `game` partition.
6. Writes ROM bytes at `0x1B0000`.
7. Verifies the ROM bytes.
8. Writes the metadata marker at `0x1A0000` **last**.

Dry run:

```bash
python3 tools/flash_rom.py --dry-run game.gbc
```

If power is lost before the metadata write, the firmware will not accept the
new ROM. Re-run the tool.

Note: `--allow-invalid-header` bypasses the flashing-time header check, but
Walnut-CGB still validates the ROM checksum at boot and refuses an invalid
checksum. Repair homebrew/hack headers before flashing.

## Building locally

```bash
arduino-cli compile \
  --fqbn esp32:esp32:esp32:FlashSize=4M \
  --build-path "$PWD/build" \
  --build-property "compiler.optimization_flags=-O3 -fomit-frame-pointer -finline-functions" \
  --build-property "compiler.cpp.extra_flags=-fno-strict-aliasing" \
  ESP32_GBC

python3 tools/verify_build.py build
```

`-fno-strict-aliasing` is required for Walnut-CGB's fast 16/32-bit DMA paths.

Generated files:

- `build/ESP32_GBC.ino.bin` - application at `0x10000`
- `build/ESP32_GBC.ino.bootloader.bin` - bootloader at `0x1000`
- `build/ESP32_GBC.ino.partitions.bin` - partition table at `0x8000`
- `build/boot_app0.bin` - OTA selector at `0xE000`

## Creating a merged image

The release workflow uses the generated `build/flash_args`, so addresses and
filenames are not guessed:

```bash
python3 -m pip install "esptool==5.3.1"

python3 tools/make_merged_image.py \
  --build-dir build \
  --output ESP32_GBC-v0.1.0-merged.bin

python3 tools/verify_release.py \
  --merged ESP32_GBC-v0.1.0-merged.bin \
  --build-dir build
```

For a custom esptool executable, pass `--esptool /path/to/esptool`.

Do not use the automatically generated `ESP32_GBC.ino.merged.bin` without
checking it; the release workflow builds the merged image explicitly from the
verified build outputs and checks the erased ROM/SPIFFS regions.
