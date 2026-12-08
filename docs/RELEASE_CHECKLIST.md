# ESP32-GBC Release Checklist

This document is both a reusable checklist for future tagged releases and a
record of what was actually verified for **v0.1.0**. Automated evidence and
physical hardware evidence are kept separate: do not mark a hardware item as
passed without recording the board, firmware file, serial output, and date.

## Release identification

| Field | Value |
|---|---|
| Project | ESP32-GBC |
| Version | v0.1.0 |
| Tag | `v0.1.0` |
| Release notes | `docs/releases/v0.1.0.md` |
| Release date | 2026-12-08 |
| Hardware validation | **PARTIAL for v0.1.0** (CGB boot/save verified; display content and controller interaction not visually verified) |

## Tested environment and prerequisites

Use these exact versions when reproducing the v0.1.0 build:

- arduino-cli **1.6.0**
- ESP32 Arduino core **3.3.12**
- Adafruit GFX Library **1.13.0**
- Adafruit ST7735 and ST7789 Library **1.12.0**
- Adafruit BusIO **1.17.4**
- esptool **5.3.1** (host tool only)
- FQBN: `esp32:esp32:esp32:FlashSize=4M`
- Flash: 4 MB, DIO, 80 MHz
- Application offset: `0x10000`
- Game partition: `0x1A0000` size `0x210000` (2 MiB ROM capacity)
- SPIFFS partition: `0x3B0000` size `0x40000`
- Required build flags:
  - `compiler.optimization_flags=-O3 -fomit-frame-pointer -finline-functions`
  - `compiler.cpp.extra_flags=-fno-strict-aliasing`

Install the pinned toolchain:

```bash
arduino-cli core install esp32:esp32@3.3.12

# --no-deps prevents ST7735's unversioned GFX dependency from upgrading GFX.
arduino-cli lib install --no-deps "Adafruit BusIO@1.17.4"
arduino-cli lib install --no-deps "Adafruit GFX Library@1.13.0"
arduino-cli lib install --no-deps "Adafruit ST7735 and ST7789 Library@1.12.0"

python3 -m venv /tmp/esptool-venv
/tmp/esptool-venv/bin/pip install "esptool==5.3.1"
```

## 1. Repository and documentation checks

- [ ] Working tree contains no generated build directories, ROMs, saves,
      `.tmp`, `.bak`, `.elf`, `.bin`, `.map`, or `.hex` files staged for commit.
- [ ] `git status --ignored` does not show a commercial ROM or save file staged
      for commit.
- [ ] `ESP32_GBC/partitions.csv` matches the intended layout:
      `nvs=0x9000/0x5000`, `otadata=0xE000/0x2000`, `app0=0x10000/0x190000`,
      `game=0x1A0000/0x210000`, `spiffs=0x3B0000/0x40000`,
      `coredump=0x3F0000/0x10000`.
- [ ] `README.md`, `CHANGELOG.md`, `THIRD_PARTY_NOTICES.md`,
      `docs/FLASHING.md`, `docs/releases/vX.Y.Z.md`, and this checklist match
      the implementation.
- [ ] `LICENSE` remains MIT and third-party notices remain intact.
- [ ] `THIRD_PARTY_NOTICES.md` credits Walnut-CGB (and Peanut-GB/SameBoy)
      rather than only Peanut-GB.
- [ ] No commercial ROM, BIOS, save, or private credential is present in Git or
      release assets.

## 2. Automated / host-side checks

Run these in the repository root:

```bash
# Python unit tests
python3 -m unittest discover -s tools/tests -v

# ROM flashing dry run: erase -> ROM write -> ROM verify -> metadata last.
python3 tools/flash_rom.py --dry-run /path/to/game.gbc

# Clean build with the pinned toolchain and custom partitions
rm -rf build
arduino-cli compile \
  --fqbn esp32:esp32:esp32:FlashSize=4M \
  --build-path "$PWD/build" \
  --build-property "compiler.optimization_flags=-O3 -fomit-frame-pointer -finline-functions" \
  --build-property "compiler.cpp.extra_flags=-fno-strict-aliasing" \
  --warnings all \
  ESP32_GBC

# Prove the build used 4 MB flash and ESP32_GBC/partitions.csv
python3 tools/verify_build.py build

# Build and verify a merged image from the generated flash_args
python3 tools/make_merged_image.py \
  --build-dir build \
  --output release/ESP32_GBC-vX.Y.Z-merged.bin \
  --esptool "/tmp/esptool-venv/bin/python -m esptool"

python3 tools/verify_release.py \
  --merged release/ESP32_GBC-vX.Y.Z-merged.bin \
  --build-dir build \
  --release-dir release

# Validate workflow YAML and whitespace
python3 - <<'PY'
import yaml
for path in (".github/workflows/compile.yml",
             ".github/workflows/release.yml"):
    yaml.safe_load(open(path))
    print(path, "OK")
PY

git diff --check
```

Each item:

- [ ] Python unit tests pass.
- [ ] ROM flashing dry run shows erase -> ROM write -> ROM verify -> metadata
      last.
- [ ] Clean compile completes without errors (benign `-Wmaybe-uninitialized`
      warnings from the ESP32 core `WString` under `-O3` are acceptable).
- [ ] `tools/verify_build.py` reports 4 MB flash, `app0=0x10000`,
      `game=0x1A0000`, `spiffs=0x3B0000`, and `max_rom_size=2097152`.
- [ ] Generated `build/partitions.csv` equals `ESP32_GBC/partitions.csv`.
- [ ] `tools/make_merged_image.py` produces a 4,194,304-byte image.
- [ ] `tools/verify_release.py` confirms all build segments, erased `game` and
      `spiffs` regions, no ROM/save files, and an app image matching the build.
- [ ] Both workflow YAML files parse.
- [ ] `git diff --check` is clean.

### v0.1.0 automated execution record

| Check | Result | Evidence |
|---|---|---|
| Python unit tests | PASS | 27 tests passed (`Ran 27 tests ... OK`) |
| ROM dry-run order | PASS | erase, ROM write, ROM verify, metadata write last |
| Clean compile | PASS | Sketch 1,117,496 bytes, globals 100,728 bytes, 0 errors, 6 core `-Wmaybe-uninitialized` warnings under `-O3` |
| Build configuration | PASS | `verify_build.py`: 4 MB DIO 80 MHz, app `0x10000`, game `0x1A0000`, max ROM `2097152`, app bin 1,117,648 bytes |
| Merged image size | PENDING | Run before publishing |
| Release workflow | PENDING | Run on tag |
| Workflow YAML | PENDING | Run before publishing |

## 3. Firmware artifact policy

- [ ] Application-only image is named `ESP32_GBC-vX.Y.Z-app.bin` and is flashed
      at **0x10000**.
- [ ] Full image is named `ESP32_GBC-vX.Y.Z-merged.bin`, is exactly
      4,194,304 bytes, and is flashed at **0x0**.
- [ ] The merged image contains bootloader (`0x1000`), partition table
      (`0x8000`), boot_app0 (`0xE000`), and application (`0x10000`).
- [ ] The merged image contains no ROM or save data; `game` and `spiffs`
      regions are erased `0xFF`.
- [ ] Release assets include `SHA256SUMS`, `LICENSE`,
      `THIRD_PARTY_NOTICES.md`, `README.md`, and `manifest.json`.
- [ ] The release workflow uploads artifacts only. It does not create a Git
      tag or GitHub Release automatically.
- [ ] No ROMs, saves, BIOS files, or private credentials are attached.

## 4. Release publication (manual)

- [ ] Final diff reviewed; only intended source and documentation changes are
      committed.
- [ ] `CHANGELOG.md`, README, release notes, and this checklist are updated.
- [ ] Commit changes and push to the default branch.
- [ ] Create and push an annotated tag matching `v*`:

  ```bash
  git tag -a vX.Y.Z -m "ESP32-GBC vX.Y.Z"
  git push origin vX.Y.Z
  ```

- [ ] Confirm the tag points at the intended commit:

  ```bash
  git rev-parse vX.Y.Z
  ```

- [ ] Wait for the tag `release` workflow to finish successfully.
- [ ] Download the uploaded artifacts from the workflow run.
- [ ] Verify the downloaded files before publishing:

  ```bash
  cd esp32-gbc-release-vX.Y.Z
  sha256sum -c SHA256SUMS
  ```

- [ ] Confirm `manifest.json` version and commit match the tag.
- [ ] Confirm the downloaded app and merged image checksums match the GitHub
      asset digests.
- [ ] Create the GitHub Release and attach all assets, including `SHA256SUMS`.
- [ ] Publish release notes that state the ROM requirement, open-AP default
      (with WPA2 opt-in), hardware validation scope, and known limitations.
- [ ] Do not upload ROMs, saves, build directories, or private credentials.

## 5. Physical hardware validation

Record board, firmware filename, serial output, tester, and date for every
item. Use a legally obtained Game Boy Color title (for example Pokémon Crystal
or The Legend of Zelda: Oracle of Seasons) plus at least one DMG title. Do not
commit the ROM.

Status for v0.1.0: **PARTIAL.** CGB/DMG boot, ROM mapping, save
write/restore and FPS were verified over serial on an ESP32-D0WD-V3. Display
content and controller interaction were not visually verified, so those boxes
remain unchecked.

Record: Board **ESP32-D0WD-V3 rev v3.1**  Flash size **4 MB**  MAC
**3c:8a:1f:af:76:ec**  Tester **opencode (automated serial)**  Date
**2026-12-08**  Firmware **ESP32-GBC v0.1.0 (O3, TFT_SPI_HZ=40MHz)**

Verified over serial: `ESP32-GBC v0.1.0`, `TFT initialized (SPI 40000000 Hz)`,
`ROM found in flash: 2097152 bytes`, `Walnut-CGB initialized successfully (Game
Boy Color mode)`, `[SAVE] wrote 32768 bytes`, `FPS ~30-40`, and the save was
loaded again after reset. A DMG ROM (Pokémon Red) also booted at ~32-38 FPS.
The AP was verified open: `[WiFi] Security: OPEN (no password)` with no
password printed.

- [ ] Fresh 4 MB install using `ESP32_GBC-vX.Y.Z-merged.bin`.
- [ ] Boot and serial diagnostics at 115200 baud.
- [ ] Serial banner reports the expected version and heap values.
- [ ] ROM flash through `tools/flash_rom.py`.
- [ ] ROM memory mapping reported by the firmware.
- [ ] TFT initialization and visible cropped image.
- [ ] CGB game renders in colour (mode reported as "Game Boy Color").
- [ ] DMG game renders with the greyscale palette (mode reported as "Game Boy (DMG)").
- [ ] SoftAP starts with SSID `ESP32-GBC` (open by default).
- [ ] If built with `-DWIFI_AP_OPEN=0`, WPA2 starts with the printed per-device password.
- [ ] Open AP is not enabled during normal validation.
- [ ] Phone/laptop controller page loads at `http://192.168.4.1`.
- [ ] Single controller connection is enforced.
- [ ] Simultaneous D-pad and button presses work.
- [ ] Disconnect/reconnect releases inputs and reconnects cleanly.
- [ ] WebSocket heartbeat survives at least 60 seconds of idling.
- [ ] Sustained gameplay for at least 30 minutes.
- [ ] In-game SAVE succeeds.
- [ ] Wait for `[SAVE] wrote ...` in the serial log.
- [ ] Power cycle the board.
- [ ] Save is restored and the game continues.
- [ ] Per-ROM save isolation: a second ROM does not load the first save.
- [ ] A 128 KiB cartridge RAM game runs; persistence reports as disabled
      rather than creating a partial save.
- [ ] Serial FPS report is recorded for the tested titles.

### v0.1.0 hardware result

| Item | Result |
|---|---|
| Board tested | ESP32-D0WD-V3 rev v3.1 (4 MB), MAC 3c:8a:1f:af:76:ec |
| Firmware tested | ESP32-GBC v0.1.0, `-O3`, TFT SPI 40 MHz |
| Serial diagnostics | Captured: CGB mode, 2 MiB ROM mmap, 32 KiB cart RAM, AP up |
| CGB gameplay test | Pokémon Gold booted in CGB mode (visual content not confirmed) |
| DMG gameplay test | Pokémon Red booted in DMG mode (visual content not confirmed) |
| Save/power-cycle test | `[SAVE] wrote 32768 bytes`; loaded again after reset |
| FPS measurement | Pokémon Gold CGB ~30-40 FPS; Pokémon Red DMG ~32-38 FPS |
| Controller page / input | Not tested |
| Overall hardware status | **PARTIAL** |

## 6. Evidence policy

- Automated evidence may be reported only from actual command output or
  workflow runs, with the run ID or command included.
- Hardware evidence requires the board, firmware filename, serial output, and
  date. A successful compile is not hardware validation.
- Do not mark a hardware checkbox from a previous release, from another board,
  or from an emulator.
- If an automated check is skipped, record why; do not mark it passed.
- If a release ships with pending hardware validation, state that explicitly in
  the release notes and keep the hardware section unchecked.
