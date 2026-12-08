# Third-Party Notices

ESP32-GBC includes or depends on the following third-party software. Their
licenses are reproduced or referenced here.

## Walnut-CGB

`ESP32_GBC/walnut_cgb.h` is part of the Walnut-CGB project, a performance
oriented Game Boy / Game Boy Color rewrite of Peanut-GB.

- Project: https://github.com/Mr-PauI/Walnut-CGB
- Copyright (c) 2025-2026 Mr. Paul
- License: MIT

This vendored copy is the ESP32-tuned snapshot used by the CYDboy project
(https://github.com/Rocka84/CYDboy), which adds `IRAM_ATTR` placement for the
hot CPU paths plus small palette/sprite fixes. Walnut-CGB is derived from
Peanut-GB, Copyright (c) 2018-2023 Mahyar Koshkouei, and contains portions
taken from the SameBoy project (https://github.com/LIJI32/SameBoy),
Copyright (c) 2015-2019 Lior Halphon, also under the MIT License.

The full MIT license text is included at the top of `walnut_cgb.h`.

## Adafruit libraries (dependencies, not vendored)

Tested and pinned versions:

- Adafruit GFX Library 1.13.0 — BSD license
- Adafruit ST7735 and ST7789 Library 1.12.0 — BSD license
- Adafruit BusIO 1.17.4 — BSD license (display library dependency)

Install these from the Arduino Library Manager when building from source.

## ESP32 Arduino core (dependency, not vendored)

- Espressif Arduino-ESP32 core 3.3.12 — LGPL-2.1
- The `base64` and `SHA1Builder` helpers used by the Wi-Fi controller and the
  `Preferences` NVS helper are provided by the ESP32 Arduino core.

## esptool (host tool, not vendored)

- esptool 5.3.1 — GPL-2.0-or-later, used only on the host for flashing and
  release image merging. It is not part of the firmware binary.

## Nintendo / Game Boy

ESP32-GBC is not affiliated with or endorsed by Nintendo. No ROMs, Nintendo
code, or Nintendo assets are included in this repository. You must own and
legally dump any ROM you use with this project.
