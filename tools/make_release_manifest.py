#!/usr/bin/env python3
"""Generate the release manifest and firmware README for ESP32-GBC."""

import argparse
import json
import os
import sys
from pathlib import Path

import flash_rom
from verify_build import parse_flash_args


CORE_VERSION = "3.3.12"
LIBRARIES = {
    "Adafruit GFX Library": "1.13.0",
    "Adafruit ST7735 and ST7789 Library": "1.12.0",
    "Adafruit BusIO": "1.17.4",
}

README_TEMPLATE = """\
# ESP32-GBC v{version} firmware

Board: ESP32 Dev Module / ESP32-WROOM-32, 4 MB flash
Core: Walnut-CGB (Game Boy / Game Boy Color)
ESP32 Arduino core: {core}
Display: ST7735 1.8" 160x128 SPI TFT

## Files

- `{app}` - application-only image. Flash at **0x10000**.
- `{merged}` - complete 4 MB image. Flash at **0x0** for a fresh install.
  It contains bootloader, partition table, boot_app0 and the application.
  The ROM and SPIFFS regions are erased (0xFF). No ROM or save data is
  included.

## Fresh install

```bash
esptool --chip esp32 --port /dev/ttyUSB0 erase-flash
esptool --chip esp32 --port /dev/ttyUSB0 write-flash 0x0 {merged}
```

On esptool v4 use `write_flash` instead of `write-flash`.

## Upgrade from ESP32-DMG

ESP32-GBC uses a different partition layout (`game` moved from 0x150000 to
0x1A0000 and `spiffs` from 0x290000 to 0x3B0000). There is no in-place upgrade
that keeps the old ROM and saves. Back up anything you need, then erase and
flash the merged image and re-flash your ROM.

## Add a ROM

Using `tools/flash_rom.py` from the project repository:

```bash
python tools/flash_rom.py --port /dev/ttyUSB0 /path/to/game.gbc
```

The `game` partition holds exactly 2 MiB of ROM data.

## Controller

Join the `ESP32-GBC` WPA2 access point. The per-device password is printed on
the serial console at 115200 baud. Then open `http://192.168.4.1`.

## Verification

```bash
sha256sum -c SHA256SUMS
```

No ROMs or Nintendo assets are included. Supply your own legally dumped ROM.

License: MIT. See LICENSE and THIRD_PARTY_NOTICES.md.
"""


def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument("--version", required=True)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--out-dir", type=Path, required=True)
    parser.add_argument("--app", required=True)
    parser.add_argument("--merged", required=True)
    parser.add_argument("--commit", default=os.environ.get("GITHUB_SHA", "local"))
    args = parser.parse_args(argv)

    try:
        parts = flash_rom.parse_partition_csv(args.build_dir / "partitions.csv")
        game = flash_rom.find_game_partition(parts)
    except flash_rom.FlashError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    opts, segments = parse_flash_args(args.build_dir / "flash_args")
    options_path = args.build_dir / "build.options.json"
    fqbn = "esp32:esp32:esp32"
    if options_path.is_file():
        fqbn = json.loads(options_path.read_text()).get("fqbn", fqbn)

    manifest = {
        "project": "ESP32-GBC",
        "version": args.version,
        "commit": args.commit,
        "board": "ESP32 Dev Module (ESP32-WROOM-32)",
        "fqbn": fqbn,
        "flash_size": opts.get("flash_size"),
        "flash_mode": opts.get("flash_mode"),
        "flash_freq": opts.get("flash_freq"),
        "esp32_arduino_core": CORE_VERSION,
        "libraries": LIBRARIES,
        "partition_layout": [
            {
                "name": part.name,
                "type": part.type,
                "subtype": part.subtype,
                "offset": f"0x{part.offset:X}",
                "size": f"0x{part.size:X}",
            }
            for part in parts
        ],
        "game_partition": {
            "offset": f"0x{game.offset:X}",
            "size": f"0x{game.size:X}",
            "max_rom_size": game.size - flash_rom.ROM_DATA_OFFSET,
        },
        "images": {
            "app": {"file": args.app, "flash_offset": "0x10000"},
            "merged": {"file": args.merged, "flash_offset": "0x0"},
        },
        "build_segments": {
            f"0x{address:X}": filename
            for address, filename in sorted(segments.items())
        },
        "contains_rom_or_save": False,
    }

    args.out_dir.mkdir(parents=True, exist_ok=True)
    (args.out_dir / "manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
    )
    (args.out_dir / "README.md").write_text(
        README_TEMPLATE.format(
            version=args.version,
            core=CORE_VERSION,
            app=args.app,
            merged=args.merged,
        ),
        encoding="utf-8",
    )

    print(json.dumps(manifest, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
