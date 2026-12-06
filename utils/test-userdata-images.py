#!/usr/bin/env python3
"""Unit tests for FBE extent classification and default-key image transforms."""

import importlib.util
import tempfile
import unittest
from pathlib import Path


SCRIPT = Path(__file__).with_name("userdata-image.py")
SPEC = importlib.util.spec_from_file_location("userdata_image", SCRIPT)
userdata_image = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(userdata_image)


class UserdataImageTest(unittest.TestCase):
    def test_ext4_image_uses_android_metadata_checksum_profile(self):
        features = userdata_image.EXT4_PROFILE_FEATURES.split(",")
        self.assertEqual(userdata_image.EXT4_PROFILE,
                         "android-metadata-csum")
        for feature in ("metadata_csum", "64bit", "quota", "encrypt"):
            with self.subTest(feature=feature):
                self.assertIn(feature, features)
        for feature in ("^metadata_csum_seed", "^flex_bg", "^uninit_bg"):
            with self.subTest(feature=feature):
                self.assertIn(feature, features)

    def test_fbe_extents_round_up_to_physical_data_units(self):
        manifest = {
            "files": [
                {
                    "path": "payload/tail.bin",
                    "kind": "regular",
                    "fscrypt": True,
                    "physical_extents": [{
                        "logical_offset": 0,
                        "physical_offset": 4096,
                        "length": 4097,
                    }],
                },
                {
                    "path": "payload/inline.bin",
                    "kind": "regular",
                    "fscrypt": True,
                    "inline_data": True,
                    "physical_extents": [],
                },
                {
                    "path": "outside.bin",
                    "kind": "regular",
                    "fscrypt": False,
                    "physical_extents": [{
                        "logical_offset": 0,
                        "physical_offset": 8192,
                        "length": 4096,
                    }],
                },
            ],
        }
        blocks, extents = userdata_image.fbe_data_blocks(manifest)
        self.assertEqual(blocks, {1, 2})
        self.assertEqual(len(extents), 1)

    def test_default_key_transform_preserves_fbe_blocks_and_decrypts(self):
        with tempfile.TemporaryDirectory(prefix="userdata-image-test-") as name:
            directory = Path(name)
            source = directory / "source.img"
            encrypted = directory / "encrypted.img"
            plain = bytes((index * 31 + 9) & 0xFF for index in range(8192))
            source.write_bytes(plain)
            userdata_image.encrypt_default_key_image(source, encrypted, {1})
            transformed = encrypted.read_bytes()
            self.assertNotEqual(transformed[:4096], plain[:4096])
            self.assertEqual(transformed[4096:], plain[4096:])
            manifest = {
                "image_sha256": userdata_image.file_sha256(encrypted),
                "fscrypt_image_sha256": userdata_image.file_sha256(source),
                "fbe_data_blocks": [1],
                "metadata_key_hex": userdata_image.METADATA_KEY.hex(),
                "dm": {
                    "iv_offset": userdata_image.IV_OFFSET,
                    "sector_size": userdata_image.SECTOR_SIZE,
                    "dun_start": userdata_image.DUN_START,
                },
            }
            userdata_image.verify_default_key_image(encrypted, manifest)


if __name__ == "__main__":
    unittest.main()
