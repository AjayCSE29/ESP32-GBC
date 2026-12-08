#!/usr/bin/env python3
"""Verify an Arduino CLI build used ESP32_GBC/partitions.csv and 4 MB flash."""

import argparse
import json
import shlex
import sys
from pathlib import Path

import flash_rom


REQUIRED_FILES = (
    "ESP32_GBC.ino.bin",
    "ESP32_GBC.ino.bootloader.bin",
    "ESP32_GBC.ino.partitions.bin",
    "boot_app0.bin",
    "flash_args",
    "partitions.csv",
    "build.options.json",
)


def parse_flash_args(path):
    tokens = []
    segments = {}

    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line:
            continue

        parts = shlex.split(line)

        if parts and parts[0].startswith("--"):
            tokens.extend(parts)
        elif len(parts) == 2:
            segments[int(parts[0], 0)] = parts[1]

    opts = {}
    for index, token in enumerate(tokens):
        if token.startswith("--") and index + 1 < len(tokens):
            opts[token.lstrip("-").replace("-", "_")] = tokens[index + 1]

    return opts, segments


def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument("build_dir", type=Path)
    parser.add_argument(
        "--source-partitions", type=Path,
        default=flash_rom.PARTITIONS_CSV,
    )
    args = parser.parse_args(argv)

    build = args.build_dir

    missing = [name for name in REQUIRED_FILES if not (build / name).is_file()]
    if missing:
        print(f"ERROR: missing build artifact(s): {', '.join(missing)}",
              file=sys.stderr)
        return 1

    opts, segments = parse_flash_args(build / "flash_args")

    if opts.get("flash_size") != "4MB":
        print(
            f"ERROR: expected 4MB flash, found {opts.get('flash_size')!r}",
            file=sys.stderr,
        )
        return 1

    expected_segments = {
        0x1000: "ESP32_GBC.ino.bootloader.bin",
        0x8000: "ESP32_GBC.ino.partitions.bin",
        0xE000: "boot_app0.bin",
        0x10000: "ESP32_GBC.ino.bin",
    }

    for address, filename in expected_segments.items():
        if segments.get(address) != filename:
            print(
                f"ERROR: flash_args address 0x{address:X}: expected "
                f"{filename}, found {segments.get(address)!r}",
                file=sys.stderr,
            )
            return 1

    try:
        source_parts = flash_rom.parse_partition_csv(args.source_partitions)
        build_parts = flash_rom.parse_partition_csv(build / "partitions.csv")
        source_game = flash_rom.find_game_partition(
            source_parts, args.source_partitions
        )
        build_game = flash_rom.find_game_partition(
            build_parts, build / "partitions.csv"
        )
    except flash_rom.FlashError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1

    if build_parts != source_parts:
        print("ERROR: build did not use the source partitions.csv", file=sys.stderr)
        return 1

    if build_game != source_game:
        print("ERROR: build 'game' partition does not match source", file=sys.stderr)
        return 1

    app_parts = [part for part in build_parts if part.name in ("app0",)]
    if len(app_parts) != 1 or app_parts[0].offset != 0x10000:
        print("ERROR: application partition is not at 0x10000", file=sys.stderr)
        return 1

    options = json.loads((build / "build.options.json").read_text())
    fqbn = options.get("fqbn", "")
    if not fqbn.startswith("esp32:esp32:esp32"):
        print(f"ERROR: unexpected FQBN {fqbn!r}", file=sys.stderr)
        return 1

    summary = {
        "fqbn": fqbn,
        "flash_size": opts.get("flash_size"),
        "flash_mode": opts.get("flash_mode"),
        "flash_freq": opts.get("flash_freq"),
        "app_offset": hex(0x10000),
        "game_offset": hex(build_game.offset),
        "game_size": hex(build_game.size),
        "max_rom_size": build_game.size - flash_rom.ROM_DATA_OFFSET,
        "artifacts": {
            name: (build / name).stat().st_size
            for name in REQUIRED_FILES
            if name.endswith(".bin")
        },
    }

    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
