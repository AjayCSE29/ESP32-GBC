import sys
import tempfile
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS_DIR))

import flash_rom  # noqa: E402


def make_rom(size=0x8000, checksum_delta=0):
    rom = bytearray(size)
    rom[0x104:0x104 + len(flash_rom.NINTENDO_LOGO)] = flash_rom.NINTENDO_LOGO
    rom[0x134:0x144] = b"TESTROM\x00\x00\x00\x00\x00"
    rom[0x147] = 0x1B  # MBC5+RAM+battery
    rom[0x148] = 0x00
    rom[0x149] = 0x03  # 32 KiB RAM

    checksum = 0
    for byte in rom[0x134:0x14D]:
        checksum = (checksum - byte - 1) & 0xFF

    rom[0x14D] = (checksum + checksum_delta) & 0xFF
    return bytes(rom)


VALID_CSV = """\
# Name, Type, SubType, Offset, Size, Flags
nvs,      data, nvs,     0x9000,   0x5000,
otadata,  data, ota,     0xe000,   0x2000,
app0,     app,  ota_0,   0x10000,  0x190000,
game,     data, 0x40,    0x1A0000, 0x210000,
spiffs,   data, spiffs,  0x3B0000, 0x40000,
coredump, data, coredump,0x3F0000, 0x10000,
"""


class PartitionTests(unittest.TestCase):
    def write_csv(self, text):
        temp = tempfile.NamedTemporaryFile(
            "w", suffix=".csv", delete=False, encoding="utf-8"
        )
        temp.write(text)
        temp.close()
        self.addCleanup(Path(temp.name).unlink)
        return Path(temp.name)

    def test_parses_project_partition_table(self):
        parts = flash_rom.parse_partition_csv()
        game = flash_rom.find_game_partition(parts)
        self.assertEqual(game.name, "game")
        self.assertEqual(game.offset, 0x1A0000)
        self.assertEqual(game.size, 0x210000)

    def test_parses_custom_csv_and_finds_game(self):
        path = self.write_csv(VALID_CSV)
        parts = flash_rom.parse_partition_csv(path)
        game = flash_rom.find_game_partition(parts, path)
        self.assertEqual(game.offset, 0x1A0000)
        self.assertEqual(game.end, 0x3B0000)

    def test_missing_partition_file_fails(self):
        with self.assertRaises(flash_rom.FlashError):
            flash_rom.parse_partition_csv(Path("/nonexistent/partitions.csv"))

    def test_missing_game_partition_fails_closed(self):
        path = self.write_csv(
            "app0, app, ota_0, 0x10000, 0x100000,\n"
            "spiffs, data, spiffs, 0x110000, 0x100000,\n"
        )
        parts = flash_rom.parse_partition_csv(path)
        with self.assertRaises(flash_rom.FlashError):
            flash_rom.find_game_partition(parts, path)

    def test_overlapping_partitions_fail(self):
        path = self.write_csv(
            "app0, app, ota_0, 0x10000, 0x200000,\n"
            "game, data, 0x40, 0x150000, 0x140000,\n"
        )
        with self.assertRaises(flash_rom.FlashError):
            flash_rom.parse_partition_csv(path)

    def test_partition_outside_flash_fails(self):
        path = self.write_csv(
            "game, data, 0x40, 0x3F0000, 0x20000,\n"
        )
        with self.assertRaises(flash_rom.FlashError):
            flash_rom.parse_partition_csv(path)

    def test_game_must_be_data_partition(self):
        path = self.write_csv(
            "game, app, ota_0, 0x10000, 0x100000,\n"
        )
        parts = flash_rom.parse_partition_csv(path)
        with self.assertRaises(flash_rom.FlashError):
            flash_rom.find_game_partition(parts, path)


class RomValidationTests(unittest.TestCase):
    def test_valid_rom_passes(self):
        rom = make_rom()
        signature = flash_rom.validate_rom(rom, 0x130000)
        self.assertEqual(signature, rom[0x130:0x150])

    def test_empty_rom_rejected(self):
        with self.assertRaises(flash_rom.FlashError):
            flash_rom.validate_rom(b"", 0x130000)

    def test_short_rom_rejected(self):
        with self.assertRaises(flash_rom.FlashError):
            flash_rom.validate_rom(b"\x00" * 0x100, 0x130000)

    def test_two_mib_rom_passes(self):
        rom = make_rom(0x200000)
        signature = flash_rom.validate_rom(rom, 0x200000)
        self.assertEqual(signature, rom[0x130:0x150])

    def test_oversized_rom_rejected(self):
        rom = make_rom(0x2000)
        with self.assertRaises(flash_rom.FlashError):
            flash_rom.validate_rom(rom, 0x1000)

    def test_bad_checksum_rejected(self):
        rom = make_rom(checksum_delta=1)
        with self.assertRaises(flash_rom.FlashError):
            flash_rom.validate_rom(rom, 0x130000)

    def test_bad_header_allowed_only_when_opted_in(self):
        rom = make_rom(checksum_delta=1)
        signature = flash_rom.validate_rom(
            rom, 0x130000, allow_invalid_header=True
        )
        self.assertEqual(len(signature), flash_rom.SIGNATURE_LENGTH)

    def test_metadata_layout(self):
        rom = make_rom()
        meta = flash_rom.build_metadata(rom)
        magic, size, signature, reserved = __import__("struct").unpack(
            "<II32sI", meta
        )
        self.assertEqual(len(meta), 44)
        self.assertEqual(magic, flash_rom.ROM_META_MAGIC)
        self.assertEqual(size, len(rom))
        self.assertEqual(signature, rom[0x130:0x150])
        self.assertEqual(reserved, 0)


class CommandOrderingTests(unittest.TestCase):
    def setUp(self):
        self.part = flash_rom.Partition(
            "game", "data", "0x40", 0x1A0000, 0x210000
        )
        self.rom_path = Path("/tmp/game.gb")
        self.meta_path = Path("/tmp/rom_meta.bin")

    def test_flash_order_v5(self):
        commands = flash_rom.build_flash_commands(
            ["esptool"], self.part, self.rom_path, self.meta_path,
            "/dev/ttyUSB0", 921600, 5,
        )
        self.assertEqual(len(commands), 4)

        erase, write_rom, verify_rom, write_meta = commands
        self.assertIn("erase-region", erase)
        self.assertIn(hex(0x1A0000), erase)
        self.assertIn("write-flash", write_rom)
        self.assertIn(hex(0x1B0000), write_rom)
        self.assertIn("verify-flash", verify_rom)
        self.assertIn(hex(0x1B0000), verify_rom)
        self.assertIn("write-flash", write_meta)
        self.assertIn(hex(0x1A0000), write_meta)

        self.assertNotIn(hex(0x1A0000), write_rom[:write_rom.index("write-flash")])
        self.assertEqual(write_meta[-2], hex(0x1A0000))
        self.assertEqual(write_meta[-1], str(self.meta_path))

    def test_flash_order_v4(self):
        commands = flash_rom.build_flash_commands(
            ["esptool"], self.part, self.rom_path, self.meta_path,
            "/dev/ttyUSB0", 921600, 4,
        )
        self.assertIn("erase_region", commands[0])
        self.assertIn("write_flash", commands[1])
        self.assertIn("verify_flash", commands[2])
        self.assertIn("write_flash", commands[3])

    def test_metadata_is_never_in_rom_write(self):
        commands = flash_rom.build_flash_commands(
            ["esptool"], self.part, self.rom_path, self.meta_path,
            "/dev/ttyUSB0", 921600, 5,
        )
        write_rom = commands[1]
        self.assertNotIn(str(self.meta_path), write_rom)
        self.assertEqual(commands[-1][-1], str(self.meta_path))

    def test_partition_offset_comes_from_csv(self):
        path = Path("/tmp/custom-partitions.csv")
        path.write_text(VALID_CSV)
        self.addCleanup(path.unlink)
        parts = flash_rom.parse_partition_csv(path)
        game = flash_rom.find_game_partition(parts, path)
        commands = flash_rom.build_flash_commands(
            ["esptool"], game, self.rom_path, self.meta_path,
            "/dev/ttyUSB0", 921600, 5,
        )
        self.assertIn(hex(0x1A0000), commands[0])
        self.assertIn(hex(0x1B0000), commands[1])


if __name__ == "__main__":
    unittest.main()
