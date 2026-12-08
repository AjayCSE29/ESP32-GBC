#!/usr/bin/env python3
"""Verify a merged ESP32-GBC firmware image before it is published."""

import argparse
import json
import sys
from pathlib import Path

import flash_rom
from verify_build import parse_flash_args


FORBIDDEN_SUFFIXES = (".gb", ".gbc", ".gba", ".sav", ".tmp", ".bak", ".state")


def region_is_erased(data, offset, size):
    return all(byte == 0xFF for byte in data[offset:offset + size])


def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument("--merged", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--release-dir", type=Path, default=None)
    parser.add_argument(
        "--partitions", type=Path, default=flash_rom.PARTITIONS_CSV
    )
    args = parser.parse_args(argv)

    problems = []

    if not args.merged.is_file():
        print("ERROR: merged image not found", file=sys.stderr)
        return 1

    try:
        parts = flash_rom.parse_partition_csv(args.partitions)
        game = flash_rom.find_game_partition(parts, args.partitions)
    except flash_rom.FlashError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1

    regions = [("game", game.offset, game.size)]
    spiffs = next((part for part in parts if part.name == "spiffs"), None)
    if spiffs is not None:
        regions.append(("spiffs", spiffs.offset, spiffs.size))

    data = args.merged.read_bytes()

    if len(data) != flash_rom.FLASH_SIZE:
        problems.append(
            f"merged image is {len(data)} bytes, expected {flash_rom.FLASH_SIZE}"
        )

    _, segments = parse_flash_args(args.build_dir / "flash_args")

    for address, filename in sorted(segments.items()):
        source = (args.build_dir / filename).read_bytes()
        end = address + len(source)

        if end > len(data):
            problems.append(f"{filename} extends past the merged image")
        elif data[address:end] != source:
            problems.append(
                f"{filename} at 0x{address:X} does not match build output"
            )

    for name, offset, size in regions:
        if not region_is_erased(data, offset, size):
            problems.append(
                f"{name} region 0x{offset:X}+0x{size:X} is not erased (0xFF)"
            )

    if args.release_dir is not None:
        for path in args.release_dir.rglob("*"):
            if path.is_file() and path.suffix.lower() in FORBIDDEN_SUFFIXES:
                problems.append(f"forbidden ROM/save file in release: {path}")

        app_candidates = sorted(args.release_dir.glob("*-app.bin"))
        if len(app_candidates) != 1:
            problems.append(
                f"expected one application image in release, found "
                f"{len(app_candidates)}"
            )
        else:
            build_app = (args.build_dir / "ESP32_GBC.ino.bin").read_bytes()
            if app_candidates[0].read_bytes() != build_app:
                problems.append(
                    f"{app_candidates[0].name} does not match build application"
                )

    if problems:
        for problem in problems:
            print(f"ERROR: {problem}", file=sys.stderr)
        return 1

    print(json.dumps({
        "merged": str(args.merged),
        "size": len(data),
        "segments": {
            f"0x{address:X}": filename
            for address, filename in sorted(segments.items())
        },
        "erased_regions": {
            name: f"0x{offset:X}+0x{size:X}"
            for name, offset, size in regions
        },
    }, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
