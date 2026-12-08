#!/usr/bin/env python3
"""Flash a Game Boy ROM into the ESP32-GBC 'game' flash partition.

The sketch memory-maps this partition directly, so no SPIFFS image or
data-upload plugin is required. Requires esptool:  pip install esptool

Safety properties:
  * The partition table is read from the project CSV; there is no hardcoded
    offset fallback.
  * The whole 'game' partition is erased first.
  * ROM bytes are written and verified before metadata is written.
  * Metadata is the final write and acts as the "ROM is valid" marker, so a
    power loss earlier in the sequence cannot expose a partially written ROM.
"""

import argparse
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
PARTITIONS_CSV = REPO_ROOT / "ESP32_GBC" / "partitions.csv"

PARTITION_LABEL = "game"
ROM_DATA_OFFSET = 0x10000
ROM_META_MAGIC = 0x4D524247  # 'GBRM'
SIGNATURE_OFFSET = 0x130
SIGNATURE_LENGTH = 32
FLASH_SIZE = 0x400000
SECTOR_SIZE = 0x1000
ROM_MIN_SIZE = 0x150

NINTENDO_LOGO = bytes.fromhex(
    "CEED6666CC0D000B03730083000C000D"
    "0008111F8889000EDCCC6EE6DDDDD999"
    "BBBB67636E0EECCCDDDC999FBBB9333E"
)


class FlashError(Exception):
    """Raised for invalid input, partition tables, or ROM files."""


@dataclass(frozen=True)
class Partition:
    name: str
    type: str
    subtype: str
    offset: int
    size: int

    @property
    def end(self):
        return self.offset + self.size


def _parse_int(value, field, line_no):
    try:
        return int(value, 0)
    except (TypeError, ValueError):
        raise FlashError(
            f"partition CSV line {line_no}: invalid {field} value {value!r}"
        ) from None


def parse_partition_csv(path=PARTITIONS_CSV):
    """Parse and validate the project partition CSV.

    Fails closed: a missing file, malformed row, overlap, out-of-range entry,
    or duplicate name is an error.
    """
    path = Path(path)

    try:
        text = path.read_text(encoding="utf-8")
    except OSError as exc:
        raise FlashError(f"cannot read partition table {path}: {exc}") from exc

    partitions = []
    seen_names = set()

    for line_no, raw in enumerate(text.splitlines(), 1):
        line = raw.split("#", 1)[0].strip()

        if not line:
            continue

        fields = [field.strip() for field in line.split(",")]

        if fields[0].lower() == "name":
            continue

        if len(fields) < 5:
            raise FlashError(
                f"partition CSV line {line_no}: expected at least 5 fields"
            )

        name, ptype, subtype = fields[0], fields[1].lower(), fields[2]
        offset = _parse_int(fields[3], "offset", line_no)
        size = _parse_int(fields[4], "size", line_no)

        if not name:
            raise FlashError(f"partition CSV line {line_no}: empty name")
        if name in seen_names:
            raise FlashError(f"partition CSV line {line_no}: duplicate {name!r}")
        if offset < 0 or size <= 0:
            raise FlashError(
                f"partition CSV line {line_no}: invalid offset/size"
            )
        if offset % SECTOR_SIZE != 0 or size % SECTOR_SIZE != 0:
            raise FlashError(
                f"partition CSV line {line_no}: offset and size must be "
                f"multiples of 0x{SECTOR_SIZE:X}"
            )
        if offset + size > FLASH_SIZE:
            raise FlashError(
                f"partition CSV line {line_no}: {name!r} exceeds the 4 MB flash"
            )

        seen_names.add(name)
        partitions.append(Partition(name, ptype, subtype, offset, size))

    if not partitions:
        raise FlashError(f"partition table {path} contains no partitions")

    ordered = sorted(partitions, key=lambda part: part.offset)

    for first, second in zip(ordered, ordered[1:]):
        if first.end > second.offset:
            raise FlashError(
                f"partitions {first.name!r} and {second.name!r} overlap"
            )

    return partitions


def find_game_partition(partitions=None, csv_path=PARTITIONS_CSV):
    """Return the 'game' partition from the actual CSV, or fail closed."""
    parts = partitions if partitions is not None else parse_partition_csv(csv_path)

    for part in parts:
        if part.name == PARTITION_LABEL:
            if part.type != "data":
                raise FlashError(
                    f"partition {PARTITION_LABEL!r} must be a data partition"
                )
            return part

    raise FlashError(
        f"partition {PARTITION_LABEL!r} not found in {csv_path}; refusing to "
        "guess a flash offset"
    )


def validate_rom(rom, max_size, allow_invalid_header=False):
    """Validate ROM size and header, returning the 32-byte save signature."""
    if not rom:
        raise FlashError("ROM file is empty")
    if len(rom) < ROM_MIN_SIZE:
        raise FlashError(
            f"file is too small to be a Game Boy ROM ({len(rom)} bytes)"
        )
    if len(rom) > max_size:
        raise FlashError(
            f"ROM is too large: {len(rom):,} bytes "
            f"(max {max_size:,} bytes for this partition)"
        )

    logo_ok = rom[0x104:0x104 + len(NINTENDO_LOGO)] == NINTENDO_LOGO
    checksum = 0
    for byte in rom[0x134:0x14D]:
        checksum = (checksum - byte - 1) & 0xFF
    checksum_ok = checksum == rom[0x14D]

    if not (logo_ok and checksum_ok) and not allow_invalid_header:
        problems = []
        if not logo_ok:
            problems.append("Nintendo logo mismatch")
        if not checksum_ok:
            problems.append("header checksum mismatch")
        raise FlashError(
            "invalid Game Boy ROM header: " + ", ".join(problems) +
            " (use --allow-invalid-header for homebrew/hacks)"
        )

    return rom[SIGNATURE_OFFSET:SIGNATURE_OFFSET + SIGNATURE_LENGTH]


def build_metadata(rom):
    """Build the 44-byte RomMeta marker written at the partition start."""
    signature = rom[SIGNATURE_OFFSET:SIGNATURE_OFFSET + SIGNATURE_LENGTH]
    return struct.pack("<II32sI", ROM_META_MAGIC, len(rom), signature, 0)


def find_esptool():
    for name in ("esptool", "esptool.py"):
        path = shutil.which(name)
        if path:
            return [path]

    tools_dir = Path.home() / ".arduino15/packages/esp32/tools/esptool_py"
    for pattern, uses_python in (("*/esptool", False), ("*/esptool.py", True)):
        for candidate in sorted(tools_dir.glob(pattern), reverse=True):
            if not candidate.is_file():
                continue
            if uses_python:
                return [sys.executable, str(candidate)]
            return [str(candidate)]

    probe = subprocess.run(
        [sys.executable, "-m", "esptool", "version"],
        capture_output=True,
        text=True,
    )
    if probe.returncode == 0:
        return [sys.executable, "-m", "esptool"]

    raise FlashError("esptool not found. Install it with: pip install esptool")


def esptool_major(base):
    result = subprocess.run(base + ["version"], capture_output=True, text=True)
    text = (result.stdout or "") + (result.stderr or "")
    match = re.search(r"v(\d+)\.", text)
    return int(match.group(1)) if match else 4


def esptool_names(major):
    if major >= 5:
        return {
            "erase": "erase-region",
            "write": "write-flash",
            "verify": "verify-flash",
            "before": "default-reset",
            "after_no_reset": "no-reset",
            "after_reset": "hard-reset",
        }
    return {
        "erase": "erase_region",
        "write": "write_flash",
        "verify": "verify_flash",
        "before": "default_reset",
        "after_no_reset": "no_reset",
        "after_reset": "hard_reset",
    }


def build_flash_commands(base, partition, rom_path, meta_path,
                         port, baud, major):
    """Build the ordered esptool commands.

    Order is intentional and is covered by tests:
      1. erase the entire game partition
      2. write ROM bytes
      3. verify ROM bytes
      4. write metadata last
    """
    names = esptool_names(major)
    rom_addr = partition.offset + ROM_DATA_OFFSET
    meta_addr = partition.offset
    common = base + [
        "--chip", "esp32",
        "--port", port,
        "--baud", str(baud),
    ]
    flash_opts = ["--flash-size", "4MB", "--flash-mode", "dio",
                  "--flash-freq", "80m"]

    return [
        common + [
            "--before", names["before"],
            "--after", names["after_no_reset"],
            names["erase"], hex(meta_addr), hex(partition.size),
        ],
        common + [
            "--before", names["before"],
            "--after", names["after_no_reset"],
            names["write"],
        ] + flash_opts + [
            hex(rom_addr), str(rom_path),
        ],
        common + [
            "--before", names["before"],
            "--after", names["after_no_reset"],
            names["verify"],
        ] + flash_opts + [
            hex(rom_addr), str(rom_path),
        ],
        common + [
            "--before", names["before"],
            "--after", names["after_reset"],
            names["write"],
        ] + flash_opts + [
            hex(meta_addr), str(meta_path),
        ],
    ]


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Flash a Game Boy ROM into the ESP32-GBC 'game' partition."
    )
    parser.add_argument("rom", type=Path, help="Path to a .gb ROM")
    parser.add_argument(
        "--port", default="/dev/ttyUSB0",
        help="Serial port (default: /dev/ttyUSB0; Windows: COM5)",
    )
    parser.add_argument(
        "--baud", type=int, default=921600,
        help="Flashing baud rate (default: 921600)",
    )
    parser.add_argument(
        "--partitions", type=Path, default=PARTITIONS_CSV,
        help="Partition CSV to read (default: ESP32_GBC/partitions.csv)",
    )
    parser.add_argument(
        "--allow-invalid-header", action="store_true",
        help="Allow a ROM with an unexpected logo/checksum (homebrew, hacks)",
    )
    parser.add_argument(
        "--dry-run", action="store_true",
        help="Print the ordered esptool commands without flashing",
    )
    args = parser.parse_args(argv)

    try:
        partitions = parse_partition_csv(args.partitions)
        part = find_game_partition(partitions, args.partitions)
        max_rom_size = part.size - ROM_DATA_OFFSET

        if max_rom_size <= 0:
            raise FlashError("invalid 'game' partition layout")

        try:
            rom = args.rom.read_bytes()
        except OSError as exc:
            raise FlashError(f"cannot read ROM: {exc}") from exc

        signature = validate_rom(
            rom, max_rom_size, args.allow_invalid_header
        )
        metadata = build_metadata(rom)
    except FlashError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    meta_addr = part.offset
    rom_addr = part.offset + ROM_DATA_OFFSET

    print(f"ROM:        {args.rom} ({len(rom):,} bytes)")
    print(f"Signature:  {signature.hex()}")
    print(f"Partition:  offset 0x{part.offset:X}, size 0x{part.size:X}")
    print(f"Metadata:   0x{meta_addr:X} (written last)")
    print(f"ROM data:   0x{rom_addr:X}")

    try:
        base = find_esptool()
        major = esptool_major(base)
    except FlashError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory() as temp_dir:
        meta_path = Path(temp_dir) / "rom_meta.bin"
        meta_path.write_bytes(metadata)

        commands = build_flash_commands(
            base, part, args.rom, meta_path, args.port, args.baud, major
        )

        for index, cmd in enumerate(commands, 1):
            print(f"Step {index}: {shlex.join(cmd)}")

            if args.dry_run:
                continue

            try:
                subprocess.run(cmd, check=True)
            except subprocess.CalledProcessError as exc:
                raise SystemExit(
                    f"esptool failed at step {index} with exit code "
                    f"{exc.returncode}; metadata was not written unless this "
                    f"was the final step"
                ) from exc

    if args.dry_run:
        print("Dry run: not flashing.")
        return 0

    print("Done. Reboot the ESP32 and connect to the ESP32-GBC access point.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
