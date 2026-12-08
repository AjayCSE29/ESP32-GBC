# ESP32-GBC

A Game Boy **and Game Boy Color** emulator for the ESP32-WROOM-32 with a 1.8"
ST7735 TFT and a phone/laptop Wi-Fi controller. Flash the firmware once, add
your own legally dumped ROM, and play.

This project is derived from [AjayCSE29/ESP32-DMG](https://github.com/AjayCSE29/ESP32-DMG).
It replaces the DMG-only Peanut-GB core with **Walnut-CGB** so Game Boy Color
titles run in full colour.

> **No ROMs or Nintendo assets are included.** Bring your own legally dumped
> Game Boy / Game Boy Color ROM. Do not commit ROMs or save files to this
> repository.

Current release: **v0.1.0**.

## 1. Overview

ESP32-GBC runs the [Walnut-CGB](https://github.com/Mr-PauI/Walnut-CGB) core on
an ESP32-WROOM-32 at 240 MHz. Walnut-CGB is a performance-oriented rewrite of
Peanut-GB that adds full CGB support: dual-bank VRAM (16 KiB), 8-bank WRAM
(32 KiB), CGB colour palettes, double-speed CPU mode and HDMA/GDMA.

The ROM lives in a raw flash partition that is memory-mapped into the ESP32
address space, so bank switches are ordinary cached flash reads. Cartridge
SRAM is mirrored to SPIFFS with a recoverable transaction so the game's own
in-game SAVE survives a power cycle. Input comes from a small HTML controller
served over Wi-Fi and a WebSocket connection.

The project targets the classic 160x144 Game Boy resolution. The ST7735 panel
is 160x128, so eight lines are cropped from the top and eight from the bottom.
This crop applies to both DMG and CGB games.

## 2. Hardware requirements

- ESP32 Dev Module / ESP32-WROOM-32 with **4 MB flash** and **no PSRAM needed**
- ST7735 1.8" 160x128 SPI TFT
- 3.3 V logic and a data-capable USB cable for flashing
- A phone or laptop with a modern browser for the controller

### Wiring

| TFT | ESP32 |
| --- | --- |
| VCC | 3.3 V |
| GND | GND |
| CS | GPIO 27 |
| DC | GPIO 26 |
| RST | GPIO 25 |
| SCLK | GPIO 18 |
| MOSI | GPIO 23 |
| LED/BL | 3.3 V |
| MISO | not used |

Pins are defined at the top of `ESP32_GBC/ESP32_GBC.ino`.

## 3. Architecture

```
ROM partition (raw flash, memory-mapped) ---> Walnut-CGB CPU/PPU (DMG + CGB)
                                                   |
                                                   v
                                       160x128 RGB565 scanline stream
                                                   |
                                                   v
                                              ST7735 over SPI

Cartridge SRAM (heap, 0-128 KiB) <--- game reads/writes
             |
             v
   debounced transactional writer ---> SPIFFS save_<hash>.sav

HTTP port 80: controller page (PROGMEM, no CDN)
WebSocket port 81: one controller, one-byte button mask
Wi-Fi: open SoftAP by default (WPA2 opt-in), preferences in NVS
```

The firmware is deliberately bounded and non-blocking:

- The HTTP/WebSocket servers are serviced once per emulated frame.
- A WebSocket read budget prevents networking from starving the emulator.
- Save writes are split into 2 KiB chunks across frames.
- Wi-Fi is skipped if free heap is too low; the emulator still runs.
- Frame pacing caps the loop at ~59.73 Hz so games do not run too fast.
  Frame-skip can be enabled at compile time on slower scenes.

## 4. Emulator details

- Walnut-CGB with `WALNUT_FULL_GBC_SUPPORT=1`; DMG and CGB ROMs both run.
- `gb_run_frame_dualfetch()` (16-bit chained dispatch) with 32-bit DMA reads.
- CGB rendering uses the core's per-scanline RGB565 palette (`fixPalette`);
  DMG rendering uses a four-shade greyscale palette.
- 160x144 output reduced to the middle 128 scanlines.
- One full-screen GRAM address window per frame, then one row append per
  visible scanline. There is no per-line SPI transaction.
- MBC1, MBC2, MBC3 (including MBC30) and MBC5 are supported, with RTC.
- No boot ROM is required; the core initialises registers as though the boot
  ROM had run.
- Walnut-CGB is not cycle-accurate. Some titles may glitch or fail to run.

`gb_init()` validates the ROM header checksum and returns
`GB_INIT_INVALID_CHECKSUM` for a bad dump. Homebrew/hacks with an invalid
checksum must be repaired before flashing (the flash tool's
`--allow-invalid-header` only bypasses the *flashing* check).

## 5. ROM storage

`ESP32_GBC/partitions.csv` defines the layout:

| Name | Type | Offset | Size | Purpose |
| --- | --- | --- | --- | --- |
| nvs | data | 0x9000 | 0x5000 | Wi-Fi password / preferences |
| otadata | data | 0xE000 | 0x2000 | OTA metadata (unused) |
| app0 | app | 0x10000 | 0x190000 | Firmware |
| game | data | 0x1A0000 | 0x210000 | Raw ROM storage |
| spiffs | data | 0x3B0000 | 0x40000 | Save files |
| coredump | data | 0x3F0000 | 0x10000 | Crash dump |

The `game` partition starts with a 44-byte `RomMeta` record:

```c
struct RomMeta {
  uint32_t magic;       // 'GBRM' (0x4D524247)
  uint32_t romSize;
  uint8_t  signature[32]; // ROM bytes 0x130..0x14F
  uint32_t reserved;
};
```

ROM bytes begin at `game + 0x10000`. At boot the firmware accepts the ROM only
when the metadata magic, size, bounds, and signature all match. The ROM is then
mapped with `esp_partition_mmap()`.

**ROM capacity:** `0x210000 - 0x10000 = 0x200000` bytes = **2,097,152 bytes
(exactly 2 MiB)**. This fits Game Boy Color titles up to 2 MiB, including
Pokémon Gold/Silver/Crystal and The Legend of Zelda: Oracle of Seasons/Ages.
Larger ROMs are rejected by the flashing tool.

There is no SPIFFS ROM fallback: the ROM is always written straight into the
raw `game` partition by `tools/flash_rom.py`.

## 6. ROM flashing

Install esptool:

```sh
python3 -m pip install "esptool==5.3.1"
```

Flash a ROM:

```sh
python3 tools/flash_rom.py --port /dev/ttyUSB0 /path/to/game.gbc
```

On Windows use `--port COM5`. The tool parses the actual partition CSV, fails
closed if the `game` partition is missing, validates the ROM header/size, and
performs this sequence:

1. Erase the entire `game` partition.
2. Write ROM bytes at `partition + 0x10000`.
3. Verify the written ROM bytes.
4. Write the metadata marker **last**.

If power is lost before step 4, the partition has no valid metadata and the
firmware will not treat a partially written ROM as valid. The old ROM is
intentionally destroyed by step 1; re-flash the ROM to recover.

Useful options:

```sh
# Show the exact ordered esptool commands without touching the device
python3 tools/flash_rom.py --dry-run game.gbc

# Custom partition table (still fails closed if 'game' is absent)
python3 tools/flash_rom.py --partitions path/to/partitions.csv game.gbc

# Homebrew or ROM hacks with a non-standard logo/checksum
python3 tools/flash_rom.py --allow-invalid-header game.gbc
```

## 7. Wi-Fi setup

The firmware starts a SoftAP named `ESP32-GBC` at `192.168.4.1`.

Security defaults:

- **The access point is open (no password) by default.** Anyone nearby can join
  and control the device while the AP is up. Do not use it on an untrusted
  network or shared space.
- Join `ESP32-GBC` and open `http://192.168.4.1`; no password is required.

Enabling WPA2:

- Build with `-DWIFI_AP_OPEN=0`. On first boot a 12-character per-device
  password is generated and stored in NVS, then printed on the serial console
  at **115200 baud**:

  ```sh
  arduino-cli compile \
    --fqbn esp32:esp32:esp32:FlashSize=4M \
    --build-property "compiler.optimization_flags=-O3 -fomit-frame-pointer -finline-functions" \
    --build-property "compiler.cpp.extra_flags=-fno-strict-aliasing -DWIFI_AP_OPEN=0" \
    ESP32_GBC
  ```

  ```
  [WiFi] Security: WPA2-PSK
  [WiFi] AP password: Xx7k...
  ```

- If the password cannot be loaded or persisted with `WIFI_AP_OPEN=0`, the
  firmware disables Wi-Fi rather than silently starting an open access point.
- To use a compile-time password instead of the generated one, add a private
  define that is **not committed**:

  ```sh
  arduino-cli compile \
    --fqbn esp32:esp32:esp32:FlashSize=4M \
    --build-property "compiler.optimization_flags=-O3 -fomit-frame-pointer -finline-functions" \
    --build-property "compiler.cpp.extra_flags=-fno-strict-aliasing -DWIFI_AP_OPEN=0 -DESP32_GBC_AP_PASSWORD=\"your-own-password\"" \
    ESP32_GBC
  ```

  The password must be 8-32 characters.

- To regenerate the per-device password, erase the NVS region (`0x9000`,
  `0x5000`) or perform a full-chip erase, then reboot. This also clears other
  preferences.

## 8. WebSocket controller

1. Join the `ESP32-GBC` AP.
2. Open `http://192.168.4.1`.
3. Wait for **CONNECTED**, then hold the on-screen buttons.

The page is embedded in the firmware (`controller_page.h`) as PROGMEM. There is
no SPIFFS dependency, CDN, or external font/image.

Protocol details:

- WebSocket on port 81, one client at a time.
- Binary (opcode 0x02) or two-hex-digit text (opcode 0x01) control packet.
- One byte is a pressed-button mask: `A=0x01, B=0x02, SELECT=0x04, START=0x08,
  RIGHT=0x10, LEFT=0x20, UP=0x40, DOWN=0x80`.
- Multiple simultaneous buttons are supported by OR-ing bits.
- Client frames must be masked and must not use fragmentation or reserved bits.
- Maximum data frame is 128 bytes; control frames are limited to 125 bytes.
- The server sends ping frames every 15 seconds and disconnects after a 45
  second heartbeat timeout.
- Input is released on disconnect, TCP close, handshake failure, or page hide.
- The handshake validates `GET`, `Upgrade`, `Connection`, WebSocket version 13,
  key length, and (when present) `Origin`. Only the AP's own origin is
  accepted.
- Buffer sizes are fixed; handshake and frame overflows are rejected.

## 9. Save persistence and recovery

Cartridge SRAM is held in the heap and mirrored to SPIFFS with a transactional
writer. The buffer is sized from the cartridge header: 0, 2 KiB, 8 KiB, 32 KiB,
64 KiB or 128 KiB. It is never truncated.

Persistence is enabled only when the whole transaction fits in the 256 KiB
SPIFFS partition. In practice:

- 0 / 2 KiB / 8 KiB / 32 KiB cartridge RAM: persistence enabled.
- 64 KiB cartridge RAM: enabled when the transaction fits.
- 128 KiB cartridge RAM: usually runs without persistence because three copies
  (active + temporary + backup) do not fit. The serial log explains this.

Files for a ROM (keyed by the ROM signature hash):

- `/save_<HASH>.sav` - active validated save.
- `/save_<HASH>.tmp` - in-progress or interrupted replacement.
- `/save_<HASH>.bak` - previous valid save during a commit.

Save header (`CartSaveHeader`):

```c
uint32_t magic;       // 'GBSV' (0x56534247)
uint32_t version;     // 1
uint8_t  romSignature[32];
uint32_t dataSize;
uint32_t reserved;
```

A file is accepted only when the magic, version, ROM signature, expected
payload length, and exact file length all match. Temporary and backup names are
never loaded as active saves. Legacy global files such as `/save.sav` and
`/save.tmp` are ignored and left untouched.

Write sequence:

1. The game writes SRAM; the firmware marks it dirty.
2. After **1.5 seconds** without further SRAM writes, chunked writing begins.
3. Data is written in **2 KiB chunks**, one chunk per frame, to `*.tmp`.
4. The temp file is re-read and validated (header + exact length).
5. The old active file is renamed to `*.bak`; the temp file is renamed to
   `*.sav`.
6. The backup is removed only after the new active file is in place.
7. On write/rename failure the old save is preserved and the writer retries
   after **5 seconds**.

Boot recovery:

- A complete, valid `*.tmp` finishes the interrupted commit.
- A valid active file is kept.
- If the active file is missing/corrupt and a valid `*.bak` exists, the backup
  is restored.
- Invalid/truncated files are discarded safely.
- Saves are isolated per ROM signature; a save for another ROM is ignored.

SPIFFS is formatted only when the partition is genuinely blank (fresh install).
A non-blank partition is never auto-formatted after a mount failure, and
automatic compaction stays disabled to protect saves.

Wait about two seconds after an in-game "Save complete" before powering off, so
the 1.5-second debounce and flush can finish. The serial log prints
`[SAVE] wrote ...` when a commit completes.

## 10. Cartridge RAM handling

| Reported cartridge RAM | Behaviour |
| --- | --- |
| 0 (no battery RAM) | Runs; no persistence needed |
| 2 KiB | Runs; persistence supported |
| 8 KiB | Runs; persistence supported |
| 32 KiB | Runs; persistence supported (guaranteed) |
| 64 KiB | Runs; persistence when the transaction fits |
| 128 KiB | Runs if heap allows; persistence usually disabled |
| MBC2 (512 half-bytes) | Runs; saved as a 512-byte payload |

The firmware never clamps a larger cartridge RAM to a smaller buffer. If the
buffer cannot be allocated from the heap the game is not started, and the
serial log explains why. If only persistence is impossible, the game still
runs:

```
[SAVE] persistence disabled: 131072-byte save does not fit the SPIFFS partition
[SAVE] the game will run, but progress will not survive power-off
```

## 11. Performance

Measured on an ESP32-D0WD-V3 (ESP32-WROOM-32) at 240 MHz with the pinned
libraries, `-O3` and a 40 MHz ST7735 SPI clock:

- Pokémon Gold (CGB, 2 MiB): **~30-40 FPS**, render ~10 ms/frame.
- Pokémon Red (DMG, 1 MiB): **~32-38 FPS** (rendering with the same display
  path).

The native DMG/CGB rate is ~59.7 FPS, so these titles run below real time on
this board. Memory-mapped flash avoids the SD-card page cache used by some
ports, so ROM bank switches are cached flash reads.

The serial diagnostics report FPS, average frame time, render time, heap, ROM
reads, emulation mode (DMG/CGB), save state, and network state every three
seconds. If a scene is slow, rebuild with `-DGBC_FRAME_SKIP=1` to emulate every
frame but draw every other frame, which trades display smoothness for game
speed. A 60 MHz display clock can help on a short, clean wiring setup; lower
`TFT_SPI_HZ` if you see corruption.

## 12. Build instructions

Pinned, tested dependency versions:

- arduino-cli **1.6.0**
- ESP32 Arduino core **3.3.12**
- Adafruit GFX Library **1.13.0**
- Adafruit ST7735 and ST7789 Library **1.12.0**
- Adafruit BusIO **1.17.4**
- esptool **5.3.1**

### Arduino CLI

```sh
arduino-cli config init
arduino-cli config add board_manager.additional_urls \
  https://espressif.github.io/arduino-esp32/package_esp32_index.json
arduino-cli core update-index
arduino-cli core install esp32:esp32@3.3.12

arduino-cli lib install --no-deps "Adafruit BusIO@1.17.4"
arduino-cli lib install --no-deps "Adafruit GFX Library@1.13.0"
arduino-cli lib install --no-deps "Adafruit ST7735 and ST7789 Library@1.12.0"

rm -rf build
arduino-cli compile \
  --fqbn esp32:esp32:esp32:FlashSize=4M \
  --build-path "$PWD/build" \
  --build-property "compiler.optimization_flags=-O3 -fomit-frame-pointer -finline-functions" \
  --build-property "compiler.cpp.extra_flags=-fno-strict-aliasing" \
  --warnings all \
  ESP32_GBC

python3 tools/verify_build.py build
```

`-fno-strict-aliasing` is required by Walnut-CGB's 16/32-bit DMA fast paths.
The `compiler.optimization_flags` override selects `-O3`; the ESP32 core
defaults to `-Os`, which measurably slows the emulator. Arduino IDE users
should build with Arduino CLI, or add the same optimization override, to get
the measured frame rates.
`tools/verify_build.py` checks that flash is 4 MB, that the generated
`partitions.csv` equals `ESP32_GBC/partitions.csv`, that `game` is present, and
that the application is at `0x10000`.

### Arduino IDE

1. Install Arduino IDE 2.x.
2. Install **esp32 by Espressif 3.3.12**.
3. Install the three pinned Adafruit libraries above.
4. Open `ESP32_GBC/ESP32_GBC.ino`.
5. Select **ESP32 Dev Module**, 4 MB flash, 240 MHz.
6. The sketch-local `partitions.csv` is used automatically.
7. Add `-fno-strict-aliasing` under *Compiler cpp extra flags*. The IDE does
   not expose the `compiler.optimization_flags` override, so an IDE build runs
   the emulator at the slower `-Os` default; use Arduino CLI for full speed.
8. Upload.

## 13. Fresh installation

Download the release files and verify checksums:

```sh
sha256sum -c SHA256SUMS
```

Erase and flash the merged 4 MB image, then add a ROM:

```sh
esptool --chip esp32 --port /dev/ttyUSB0 erase-flash
esptool --chip esp32 --port /dev/ttyUSB0 write-flash 0x0 \
  ESP32_GBC-v0.1.0-merged.bin
python3 tools/flash_rom.py --port /dev/ttyUSB0 /path/to/game.gbc
```

On esptool v4 use `write_flash` instead of `write-flash`. The merged image
contains only bootloader, partition table, boot_app0, and application; the ROM
and SPIFFS regions are erased 0xFF and contain no ROM or save data.

## 14. Upgrade from ESP32-DMG

The ESP32-GBC partition layout is **different** from ESP32-DMG v1.0.0:

- ESP32-DMG: `app0=0x10000/0x140000`, `game=0x150000`, `spiffs=0x290000`.
- ESP32-GBC: `app0=0x10000/0x190000`, `game=0x1A0000`, `spiffs=0x3B0000`.

There is no in-place upgrade that preserves the old ROM and saves because the
regions moved. Back up saves if you need them, then do a full-chip erase,
flash the merged ESP32-GBC image, and re-flash your ROM. Saves use the same
`GBSV` v1 header and per-ROM signature keying, so a save copied into the new
SPIFFS partition before boot will be validated normally.

## 15. Troubleshooting

- **No `ESP32-GBC` network:** check USB power and the serial log for
  `[WiFi] AP start FAILED`. The firmware does not fall back to open mode.
- **Wi-Fi asks for a password:** this firmware builds an open AP by default.
  If you built with `-DWIFI_AP_OPEN=0`, read `[WiFi] AP password` at 115200
  baud or from NVS.
- **Cannot join the AP:** forget the network and retry; ESP32 Wi-Fi is 2.4 GHz
  only.
- **Page does not load:** connect to the AP and open `http://192.168.4.1` (not
  HTTPS).
- **`ROM partition 'game' not found`:** the custom partition table is not
  flashed. Use the merged release image or rebuild with `partitions.csv`.
- **`ROM not found or metadata is invalid`:** flash a ROM with
  `tools/flash_rom.py`.
- **`invalid Game Boy ROM header`:** use a valid dump, or
  `--allow-invalid-header` only for homebrew/hacks you trust. Note that
  Walnut-CGB still rejects a bad checksum at boot.
- **`GB initialization failed: 2`:** the cartridge MBC type is not supported.
- **`[CART] ERROR`: cartridge RAM will not fit:** close other heap users or
  use a game with a smaller cartridge RAM.
- **Save not persisting:** look for `[SAVE] wrote ...` in the serial log and
  wait about two seconds after the in-game save before powering off.
- **`[SAVE] persistence disabled`:** the cartridge RAM is too large for the
  SPIFFS transaction; see section 10.
- **`[SAVE] save file invalid ... ignored`:** the save is truncated, corrupt,
  or belongs to a different ROM signature.
- **Occasional save write pause:** SPIFFS garbage collection; automatic
  compaction is intentionally disabled for save safety.

## 16. Known limitations

- **No audio/APU.** Walnut-CGB needs an external APU and audio output path.
- **No physical buttons.** Input is Wi-Fi only.
- **Display crop.** Eight lines are hidden at the top and eight at the bottom.
- **No boot ROM UI.** The CGB boot animation is skipped; games start directly.
- **RTC is session-only.** MBC3 clocks tick while powered but the time is not
  saved across reboots.
- **No save states, rewind, fast-forward, or link cable.**
- **One WebSocket controller at a time.**
- **Below-native frame rate on some titles.** Enable `GBC_FRAME_SKIP` if needed.
- **ROM capacity.** Exactly 2 MiB in the `game` partition.
- **Cartridge RAM persistence.** 32 KiB guaranteed; 128 KiB games usually run
  without persistence.
- **Invalid-checksum ROM hacks are rejected by the core.**
- **No OTA updates.** Flash over USB.
- **No automatic SPIFFS compaction.** Chosen deliberately to protect saves.
- **Walnut-CGB accuracy limitations.** Some titles may glitch or fail.

## 17. Legal notices

- This project contains no ROMs, no Nintendo code, and no Nintendo assets.
- You must own and legally dump any ROM you use.
- Do not commit ROMs, BIOS files, or save files to Git or release assets.
- Not affiliated with or endorsed by Nintendo.
- Walnut-CGB is MIT-licensed; see `THIRD_PARTY_NOTICES.md`.

## 18. Third-party credits

- [Walnut-CGB](https://github.com/Mr-PauI/Walnut-CGB) by Mr. Paul (MIT), a
  Peanut-GB rewrite with CGB support. This tree vendors the ESP32-tuned copy
  used by [CYDboy](https://github.com/Rocka84/CYDboy).
- [Peanut-GB](https://github.com/deltabeard/Peanut-GB) by Mahyar Koshkouei
  (MIT), including portions from SameBoy.
- Adafruit GFX Library and Adafruit ST7735/ST7789 Library (BSD).
- Adafruit BusIO (BSD).
- ESP32 Arduino core, `base64`, `SHA1Builder`, and `Preferences` helpers from
  Espressif (LGPL-2.1 and related licenses).

See `THIRD_PARTY_NOTICES.md` for details.

## 19. Repository layout

```
ESP32-GBC/
├── README.md
├── CHANGELOG.md
├── LICENSE
├── THIRD_PARTY_NOTICES.md
├── .github/workflows/
│   ├── compile.yml
│   └── release.yml
├── docs/
│   ├── FLASHING.md
│   ├── RELEASE_CHECKLIST.md
│   └── releases/v0.1.0.md
├── tools/
│   ├── flash_rom.py
│   ├── verify_build.py
│   ├── verify_release.py
│   ├── make_merged_image.py
│   ├── make_release_manifest.py
│   └── tests/
└── ESP32_GBC/
    ├── ESP32_GBC.ino
    ├── controller_page.h
    ├── walnut_cgb.h
    ├── version.all
    └── partitions.csv
```

## License

MIT — see [LICENSE](LICENSE).
