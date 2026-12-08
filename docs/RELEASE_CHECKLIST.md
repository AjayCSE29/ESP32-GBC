# ESP32-GBC Release Checklist

This document is both a reusable checklist for future tagged releases and a
record of what was actually verified for **v1.0.0**. Automated evidence and
physical hardware evidence are kept separate: do not mark a hardware item as
passed without recording the board, firmware file, serial output, and date.

## Release identification

| Field | Value |
|---|---|
| Project | ESP32-GBC |
| Version | v1.0.0 |
| Tag | `v1.0.0` |
| Release notes | `docs/releases/v1.0.0.md` |
| Release date | 2026-12-08 |
| GitHub Release | <https://github.com/AjayCSE29/ESP32-GBC/releases/tag/v1.0.0> |
| Release workflow | Run `48063001015` (success) |
| Hardware validation | **PARTIAL / owner-accepted**: emulator validated on the pre-release open-AP build; v1.0.0 ships WPA2 by default but was not re-flashed to the board |

## Tested environment and prerequisites

Use these exact versions when reproducing the v1.0.0 build:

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

### v1.0.0 automated execution record

| Check | Result | Evidence |
|---|---|---|
| Python unit tests | PASS | 27 tests passed (`Ran 27 tests ... OK`) |
| ROM dry-run order | PASS | erase, ROM write, ROM verify, metadata write last |
| Clean compile | PASS | Sketch 1,118,836 bytes, globals 100,760 bytes, 0 errors, 6 core `-Wmaybe-uninitialized` warnings under `-O3` |
| Build configuration | PASS | `verify_build.py`: 4 MB DIO 80 MHz, app `0x10000`, game `0x1A0000`, max ROM `2097152`, app bin 1,118,992 bytes |
| Merged image size | PASS | 4,194,304 bytes; `verify_release.py` confirms erased `game`/`spiffs` and app at `0x10000` |
| Release workflow | PASS | Run `48063001015` on tag `v1.0.0`; GitHub Release created with all 7 assets |
| Workflow YAML | PASS | Both workflow files parse |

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
- [ ] The tag workflow builds, verifies, uploads artifacts, and creates the
      GitHub Release using `docs/releases/vX.Y.Z.md`.
- [ ] No ROMs, saves, BIOS files, or private credentials are attached.

## 4. Release publication (tag-triggered workflow)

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
- [ ] Confirm the workflow created the GitHub Release for the tag, with the app,
      merged image, manifest, README, LICENSE, notices, and `SHA256SUMS`
      attached and the notes from `docs/releases/vX.Y.Z.md`.
- [ ] Download the uploaded artifacts from the workflow run and verify:

  ```bash
  cd esp32-gbc-release-vX.Y.Z
  sha256sum -c SHA256SUMS
  ```

- [ ] Confirm `manifest.json` version and commit match the tag.
- [ ] Confirm the downloaded app and merged image checksums match the GitHub
      asset digests.
- [ ] Do not upload ROMs, saves, build directories, or private credentials.

### v1.0.0 publication record

| Item | Result |
|---|---|
| Tag | `v1.0.0` at `9a2bb1a` (annotated tag `f356af1`) |
| Release workflow | Success: run `48063001015` |
| GitHub Release | <https://github.com/AjayCSE29/ESP32-GBC/releases/tag/v1.0.0> |
| Assets attached | 7 of 7 (`app`, `merged`, `manifest.json`, `README.md`, `LICENSE`, `THIRD_PARTY_NOTICES.md`, `SHA256SUMS`) |
| App image | 1,119,008 bytes |
| Merged image | 4,194,304 bytes |
| Download checksums | PASS (`sha256sum -c SHA256SUMS`) |
| Firmware version banner | `ESP32-GBC v1.0.0 (Walnut-CGB)` |

## 5. Physical hardware validation

Record board, firmware filename, serial output, tester, and date for every
item. Use a legally obtained Game Boy Color title (for example Pokémon Crystal
or The Legend of Zelda: Oracle of Seasons) plus at least one DMG title. Do not
commit the ROM.

Status for v1.0.0: **PARTIAL / OWNER-ACCEPTED.** The emulator was validated
over serial on a pre-release **open-AP** build. The owner chose to leave the
board on that open build and ship WPA2 as the public default, so the v1.0.0
WPA2 build was not re-flashed or re-tested. The emulator code paths are
identical; only the default Wi-Fi security mode and version string differ.
Controller-page, visual-display, and in-game-save-across-unplug checks remain
unverified and are explicitly accepted for this release.

Record: Board **ESP32-D0WD-V3 rev v3.1**  Flash size **4 MB**  MAC
**3c:8a:1f:af:76:ec**  Tester **opencode (automated serial)**  Date
**2026-12-08**  Firmware **ESP32-GBC v1.0.0 (O3, TFT_SPI_HZ=40MHz)**

Prior v0.1.0 open-AP spot-check over serial: `TFT initialized (SPI 40000000
Hz)`, `ROM found in flash: 2097152 bytes`, `Walnut-CGB initialized successfully
(Game Boy Color mode)`, `[SAVE] wrote 32768 bytes`, `FPS ~30-40`, and the save
loaded again after reset. A DMG ROM (Pokémon Red) also booted at ~32-38 FPS.
The open AP printed `[WiFi] Security: OPEN (no password)`. The v1.0.0 WPA2
build has **not yet** been re-flashed or validated.

- [ ] Fresh 4 MB install using `ESP32_GBC-vX.Y.Z-merged.bin`.
- [ ] Boot and serial diagnostics at 115200 baud.
- [ ] Serial banner reports the expected version and heap values.
- [ ] ROM flash through `tools/flash_rom.py`.
- [ ] ROM memory mapping reported by the firmware.
- [ ] TFT initialization and visible cropped image.
- [ ] CGB game renders in colour (mode reported as "Game Boy Color").
- [ ] DMG game renders with the greyscale palette (mode reported as "Game Boy (DMG)").
- [ ] WPA2 SoftAP starts with SSID `ESP32-GBC` and the printed per-device password.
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

### v1.0.0 hardware result

| Item | Result |
|---|---|
| Board tested | ESP32-D0WD-V3 rev v3.1 (4 MB), MAC 3c:8a:1f:af:76:ec |
| Firmware tested | Pre-release open-AP build (`-O3`, TFT SPI 40 MHz); v1.0.0 WPA2 build not re-flashed |
| Serial diagnostics | Prior build: CGB mode, 2 MiB ROM mmap, 32 KiB cart RAM, AP up |
| CGB gameplay test | Pokémon Gold booted in CGB mode (visual content not confirmed) |
| DMG gameplay test | Pokémon Red booted in DMG mode (visual content not confirmed) |
| Save/power-cycle test | `[SAVE] wrote 32768 bytes`; loaded again after reset |
| FPS measurement | Pokémon Gold CGB ~30-40 FPS; Pokémon Red DMG ~32-38 FPS |
| Controller page / input | Not tested; accepted |
| WPA2 AP | Not hardware-tested; release default accepted by owner |
| In-game save across unplug | Not tested (reset-only reload proven); accepted |
| Overall hardware status | **PARTIAL (owner-accepted for v1.0.0)** |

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
