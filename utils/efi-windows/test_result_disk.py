# SPDX-License-Identifier: LGPL-3.0-or-later

from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

from result_disk import create, image_spec, validate_probe, DISK_SIZE, PARTITION_LBA, PARTITION_OFFSET, PARTITION_SECTORS


@unittest.skipUnless(shutil.which("mkfs.fat") and shutil.which("mcopy"), "FAT host tools required")
class ResultDiskTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="windows-proof-")
        self.addCleanup(self.temporary.cleanup)
        self.directory = Path(self.temporary.name)
        self.image = self.directory / "proof disk.img"
        self.batch = Path(__file__).with_name("accept.cmd")
        self.case = self.directory / "case.id"
        self.case.write_bytes(b"EFI-TEST-CASE-partition-regression\n")
        create(self.image, self.batch, self.case)

    def read(self, name):
        return subprocess.run(
            ["mcopy", "-i", image_spec(self.image), "::" + name, "-"],
            check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        ).stdout

    def test_standard_mbr_and_fat_partition(self):
        with self.image.open("rb") as stream:
            mbr = stream.read(512)
            stream.seek(PARTITION_OFFSET)
            boot = stream.read(512)
        self.assertEqual(self.image.stat().st_size, DISK_SIZE)
        self.assertEqual(mbr[510:], b"\x55\xaa")
        self.assertNotEqual(mbr[440:444], bytes(4))
        self.assertEqual(mbr[450], 0x0e)
        self.assertEqual(struct.unpack_from("<II", mbr, 454), (PARTITION_LBA, PARTITION_SECTORS))
        self.assertFalse(any(mbr[462:510]))
        self.assertEqual(struct.unpack_from("<I", boot, 28)[0], PARTITION_LBA)
        self.assertEqual(boot[54:62], b"FAT16   ")

    def test_seed_and_result_read_use_partition_offset(self):
        self.assertEqual(self.read("EFITEST.CMD"), self.batch.read_bytes())
        self.assertEqual(self.read("EFITEST.ID"), self.case.read_bytes())
        result = self.directory / "fixture-result.txt"
        result.write_bytes(b"host FAT read regression only\n")
        subprocess.run(["mcopy", "-i", image_spec(self.image), str(result), "::EFIRESULT.TXT"], check=True)
        self.assertEqual(self.read("EFIRESULT.TXT"), result.read_bytes())
        root = subprocess.run(["mcopy", "-i", str(self.image), "::EFITEST.ID", "-"],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.assertNotEqual(root.returncode, 0)

    def test_rejects_missing_or_misdirected_partition(self):
        for position, value in ((510, b"\0\0"), (450, b"\0"), (454, struct.pack("<I", 0))):
            with self.subTest(position=position):
                with self.image.open("r+b") as stream:
                    stream.seek(position)
                    original = stream.read(len(value))
                    stream.seek(position)
                    stream.write(value)
                with self.assertRaises(RuntimeError):
                    image_spec(self.image)
                with self.image.open("r+b") as stream:
                    stream.seek(position)
                    stream.write(original)

    def test_create_never_overwrites_an_existing_disk(self):
        with self.image.open("rb") as stream:
            original = stream.read(512)
        with self.assertRaises(FileExistsError):
            create(self.image, self.batch, self.case)
        with self.image.open("rb") as stream:
            self.assertEqual(stream.read(512), original)

    def test_rejects_non_arm64_probe(self):
        probe = self.directory / "probe.exe"
        data = bytearray(0x100)
        data[:2] = b"MZ"
        struct.pack_into("<I", data, 0x3c, 0x40)
        data[0x40:0x44] = b"PE\0\0"
        struct.pack_into("<H", data, 0x44, 0x8664)
        struct.pack_into("<H", data, 0x58, 0x20b)
        probe.write_bytes(data)
        with self.assertRaisesRegex(RuntimeError, "ARM64"):
            validate_probe(probe)


if __name__ == "__main__":
    unittest.main()
