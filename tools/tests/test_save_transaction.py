"""Host-side model of the ESP32-GBC save transaction.

This does not execute the C++ firmware. It mirrors the ordering rules in
ESP32_GBC.ino (temp -> backup -> active) and injects power-loss points so the
recovery invariants can be checked on CI without hardware.
"""

import unittest


class Crash(Exception):
    pass


class SimFs:
    def __init__(self):
        self.files = {}

    def exists(self, path):
        return path in self.files

    def remove(self, path):
        self.files.pop(path, None)

    def rename(self, src, dst):
        if src not in self.files:
            return False
        self.files[dst] = self.files.pop(src)
        return True


ACTIVE = "/save_AB.sav"
TEMP = "/save_AB.tmp"
BACKUP = "/save_AB.bak"


def make_file(payload, signature=b"S" * 32):
    return (b"HDR" + signature, payload)


def is_valid(fs, path, expected_len, signature=b"S" * 32):
    record = fs.files.get(path)
    if record is None:
        return False
    header, payload = record
    return (
        header == b"HDR" + signature
        and len(payload) == expected_len
    )


def commit(fs, source, expected_len, crash_at=None):
    active_valid = is_valid(fs, ACTIVE, expected_len)
    active_exists = fs.exists(ACTIVE)

    if active_valid:
        if fs.exists(BACKUP):
            fs.remove(BACKUP)
            if crash_at == "after_backup_remove":
                raise Crash()
    elif active_exists:
        fs.remove(ACTIVE)
        if crash_at == "after_invalid_active_remove":
            raise Crash()

    if active_valid:
        assert fs.rename(ACTIVE, BACKUP)
        if crash_at == "after_active_to_backup":
            raise Crash()

    assert fs.rename(source, ACTIVE)
    if crash_at == "after_temp_to_active":
        raise Crash()

    if fs.exists(BACKUP):
        fs.remove(BACKUP)

    return True


def recover(fs, expected_len, signature=b"S" * 32):
    temp_valid = is_valid(fs, TEMP, expected_len, signature)

    if temp_valid:
        try:
            commit(fs, TEMP, expected_len)
            return "promoted-temp"
        except Crash:
            pass

    if is_valid(fs, ACTIVE, expected_len, signature):
        if not temp_valid:
            if fs.exists(TEMP):
                fs.remove(TEMP)
            if fs.exists(BACKUP):
                fs.remove(BACKUP)
        return "kept-active"

    if is_valid(fs, BACKUP, expected_len, signature):
        if fs.exists(ACTIVE):
            fs.remove(ACTIVE)
        fs.rename(BACKUP, ACTIVE)
        if not temp_valid and fs.exists(TEMP):
            fs.remove(TEMP)
        return "restored-backup"

    if not temp_valid:
        for path in (ACTIVE, TEMP, BACKUP):
            fs.remove(path)
        return "fresh"

    return "retained-temp"


class SaveTransactionTests(unittest.TestCase):
    def setUp(self):
        self.fs = SimFs()
        self.old = b"old-save" * 8
        self.new = b"new-save" * 8

    def seed_old(self):
        self.fs.files[ACTIVE] = make_file(self.old)

    def seed_temp_new(self):
        self.fs.files[TEMP] = make_file(self.new)

    def test_normal_commit_replaces_active(self):
        self.seed_old()
        self.seed_temp_new()
        commit(self.fs, TEMP, len(self.new))
        self.assertTrue(is_valid(self.fs, ACTIVE, len(self.new)))
        self.assertNotIn(TEMP, self.fs.files)
        self.assertNotIn(BACKUP, self.fs.files)

    def test_crash_after_backup_remove_keeps_old_until_recovery(self):
        self.seed_old()
        self.fs.files[BACKUP] = make_file(self.old)
        self.seed_temp_new()
        with self.assertRaises(Crash):
            commit(self.fs, TEMP, len(self.new), crash_at="after_backup_remove")
        self.assertTrue(is_valid(self.fs, ACTIVE, len(self.old)))
        self.assertEqual(recover(self.fs, len(self.new)), "promoted-temp")
        self.assertTrue(is_valid(self.fs, ACTIVE, len(self.new)))

    def test_crash_after_active_to_backup_recovers_new_save(self):
        self.seed_old()
        self.seed_temp_new()
        with self.assertRaises(Crash):
            commit(self.fs, TEMP, len(self.new), crash_at="after_active_to_backup")
        self.assertFalse(self.fs.exists(ACTIVE))
        self.assertTrue(is_valid(self.fs, BACKUP, len(self.old)))
        self.assertEqual(recover(self.fs, len(self.new)), "promoted-temp")
        self.assertTrue(is_valid(self.fs, ACTIVE, len(self.new)))

    def test_crash_after_temp_to_active_keeps_new_save(self):
        self.seed_old()
        self.seed_temp_new()
        with self.assertRaises(Crash):
            commit(self.fs, TEMP, len(self.new), crash_at="after_temp_to_active")
        self.assertTrue(is_valid(self.fs, ACTIVE, len(self.new)))
        self.assertTrue(is_valid(self.fs, BACKUP, len(self.old)))
        self.assertEqual(recover(self.fs, len(self.new)), "kept-active")
        self.assertNotIn(BACKUP, self.fs.files)

    def test_interrupted_temp_write_is_discarded(self):
        self.seed_old()
        self.fs.files[TEMP] = make_file(b"partial")
        self.assertEqual(recover(self.fs, len(self.new)), "kept-active")
        self.assertTrue(is_valid(self.fs, ACTIVE, len(self.old)))
        self.assertNotIn(TEMP, self.fs.files)

    def test_corrupt_active_restores_backup(self):
        self.fs.files[ACTIVE] = make_file(b"corrupt")
        self.fs.files[BACKUP] = make_file(self.old)
        self.assertEqual(recover(self.fs, len(self.new)), "restored-backup")
        self.assertTrue(is_valid(self.fs, ACTIVE, len(self.old)))

    def test_no_valid_save_starts_fresh_safely(self):
        self.fs.files[ACTIVE] = make_file(b"corrupt")
        self.fs.files[TEMP] = make_file(b"partial")
        self.fs.files[BACKUP] = make_file(b"also-corrupt")
        self.assertEqual(recover(self.fs, len(self.new)), "fresh")
        self.assertFalse(self.fs.files)

    def test_wrong_signature_is_never_promoted(self):
        self.fs.files[TEMP] = make_file(self.new, signature=b"X" * 32)
        self.assertEqual(recover(self.fs, len(self.new)), "fresh")
        self.assertNotIn(TEMP, self.fs.files)


if __name__ == "__main__":
    unittest.main()
