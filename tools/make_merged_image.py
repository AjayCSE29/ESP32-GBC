#!/usr/bin/env python3
"""Merge Arduino build outputs into a full 4 MB ESP32 flash image.

The segment list comes from the generated build/flash_args, not from
hardcoded filenames or offsets. Gaps (including the ROM and SPIFFS regions)
are filled with 0xFF by esptool.
"""

import argparse
import shlex
import subprocess
import sys
from pathlib import Path

from verify_build import parse_flash_args


def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument(
        "--esptool",
        default=f"{shlex.quote(sys.executable)} -m esptool",
        help="esptool command prefix (default: python -m esptool)",
    )
    args = parser.parse_args(argv)

    opts, segments = parse_flash_args(args.build_dir / "flash_args")

    if not segments:
        print("ERROR: no flash segments found in build/flash_args",
              file=sys.stderr)
        return 1

    args.output.parent.mkdir(parents=True, exist_ok=True)
    base = shlex.split(args.esptool)
    cmd = base + [
        "--chip", "esp32",
        "merge-bin",
        "--output", str(args.output),
        "--flash-mode", opts.get("flash_mode", "dio"),
        "--flash-freq", opts.get("flash_freq", "80m"),
        "--flash-size", opts.get("flash_size", "4MB"),
        "--pad-to-size", "4MB",
    ]

    for address, filename in sorted(segments.items()):
        cmd.extend([hex(address), str(args.build_dir / filename)])

    print("Running:", shlex.join(cmd))

    try:
        subprocess.run(cmd, check=True)
    except subprocess.CalledProcessError as exc:
        print(f"ERROR: esptool merge-bin failed with {exc.returncode}",
              file=sys.stderr)
        return exc.returncode

    return 0


if __name__ == "__main__":
    sys.exit(main())
