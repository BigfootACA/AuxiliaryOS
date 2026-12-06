#!/usr/bin/env python3
"""Known-vector and boundary tests for the userdata crypto reference."""

import unittest

import userdata_crypto as crypto


class AESReferenceTest(unittest.TestCase):
    def test_aes256_block_fips197(self):
        key = bytes.fromhex("000102030405060708090a0b0c0d0e0f"
                            "101112131415161718191a1b1c1d1e1f")
        plain = bytes.fromhex("00112233445566778899aabbccddeeff")
        cipher = bytes.fromhex("8ea2b7ca516745bfeafc49904b496089")
        for use_cryptography in (False, True):
            aes = crypto._AES256(key, use_cryptography=use_cryptography)
            self.assertEqual(aes.encrypt_block(plain), cipher)
            self.assertEqual(aes.decrypt_block(cipher), plain)

    def test_aes256_xts_linux_vector(self):
        key = bytes.fromhex(
            "27182818284590452353602874713526"
            "62497757247093699959574966967627"
            "31415926535897932384626433832795"
            "02884197169399375105820974944592")
        tweak = bytes.fromhex("ff000000000000000000000000000000")
        plain = bytes(range(32))
        expected = bytes.fromhex(
            "1c3b3a102f770386e4836c99e370cf9b"
            "ea00803f5e482357a4ae12d414a3e63b")
        self.assertEqual(crypto.aes256_xts_crypt(key, tweak, plain), expected)
        self.assertEqual(crypto._xts_crypt_python(key, tweak, plain, False),
                         expected)
        self.assertEqual(crypto.aes256_xts_crypt(key, tweak, expected, True),
                         plain)

    def test_xts_ciphertext_stealing_lengths(self):
        key = bytes(range(64))
        for length in (16, 17, 31, 32, 33, 47, 48, 4096):
            with self.subTest(length=length):
                plain = bytes((index * 29 + 7) & 0xFF
                              for index in range(length))
                encrypted = crypto.aes256_xts_crypt(key, 0x12345678, plain)
                self.assertEqual(len(encrypted), length)
                self.assertEqual(crypto.aes256_xts_crypt(
                    key, 0x12345678, encrypted, decrypt=True), plain)

    def test_aes256_cbc_cts_roundtrips_and_full_block_order(self):
        key = bytes(range(32))
        iv = bytes(range(16, 32))
        for length in (16, 17, 31, 32, 33, 47, 48, 64):
            with self.subTest(length=length):
                plain = bytes((index * 11 + 5) & 0xFF
                              for index in range(length))
                encrypted = crypto.aes256_cts_cbc_crypt(key, iv, plain)
                self.assertEqual(len(encrypted), length)
                self.assertEqual(crypto.aes256_cts_cbc_crypt(
                    key, iv, encrypted, decrypt=True), plain)
        plain = bytes(range(32))
        aes = crypto._AES256(key)
        first = crypto._cbc_encrypt_block(aes, plain[:16], iv)
        second = crypto._cbc_encrypt_block(aes, plain[16:], first)
        self.assertEqual(crypto.aes256_cts_cbc_crypt(key, iv, plain),
                         second + first)


class FscryptReferenceTest(unittest.TestCase):
    def test_hkdf_sha512_linux_context_vector(self):
        key = bytes(range(32))
        nonce = bytes(range(16))
        self.assertEqual(
            crypto.hkdf_sha512(key, crypto.HKDF_CONTEXT_PER_FILE_ENC_KEY,
                               nonce, 64).hex(),
            "c7c18d09121e47c421e38f730b13651d"
            "2404a70905f1a9c8eb1fc4a3f6e2e81d"
            "ce7f7d7051a290b5284de5edd073a02b"
            "fe6e5d46e7691267ee7c64c2b25dd632")

    def test_mode_key_derivation_and_uuid_binding(self):
        key = bytes(range(32))
        nonce = bytes(range(16))
        uuid = bytes.fromhex("00112233445566778899aabbccddeeff")
        per_file = crypto.derive_fscrypt_key(
            key, nonce, crypto.FSCRYPT_MODE_AES_256_XTS)
        direct = crypto.derive_fscrypt_key(
            key, nonce, crypto.FSCRYPT_MODE_AES_256_XTS,
            crypto.FSCRYPT_POLICY_FLAG_DIRECT_KEY)
        ino64 = crypto.derive_fscrypt_key(
            key, nonce, crypto.FSCRYPT_MODE_AES_256_XTS,
            crypto.FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64, uuid)
        ino32 = crypto.derive_fscrypt_key(
            key, nonce, crypto.FSCRYPT_MODE_AES_256_XTS,
            crypto.FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32, uuid)
        self.assertEqual(len({per_file, direct, ino64, ino32}), 4)
        with self.assertRaises(ValueError):
            crypto.derive_fscrypt_key(
                key, nonce, crypto.FSCRYPT_MODE_AES_256_XTS,
                crypto.FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64)

    def test_iv_layouts_and_siphash_vector(self):
        self.assertEqual(crypto.fscrypt_iv(
            0x12345678, 0x9abcdef0,
            crypto.FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64).hex(),
            "f0debc9a785634120000000000000000")
        siphash_key = bytes(range(16))
        self.assertEqual(crypto.siphash24(siphash_key, b""),
                         0x726FDB47DD0E0E31)
        self.assertEqual(crypto.fscrypt_iv(
            5, 7, crypto.FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32,
            inode_hash_key=siphash_key)[:4],
            ((crypto.siphash24(siphash_key, (5).to_bytes(8, "little")) + 7)
             & 0xFFFFFFFF).to_bytes(4, "little"))
        nonce = bytes(range(16))
        self.assertEqual(crypto.fscrypt_iv(
            99, 3, crypto.FSCRYPT_POLICY_FLAG_DIRECT_KEY, nonce),
            (3).to_bytes(8, "little") + nonce[:8])

    def test_filename_padding_and_roundtrip(self):
        master = bytes(range(32))
        nonce = bytes(range(16))
        name = b"fixture-name"
        encrypted = crypto.fscrypt_encrypt_filename(
            master, nonce, 17, name, pad_to=16)
        self.assertEqual(len(encrypted), 16)
        self.assertEqual(crypto.fscrypt_decrypt_filename(
            master, nonce, 17, encrypted), name)

    def test_invalid_policy_flags_fail_closed(self):
        key = bytes(range(32))
        nonce = bytes(range(16))
        with self.assertRaises(ValueError):
            crypto.derive_fscrypt_key(key, nonce, crypto.FSCRYPT_MODE_AES_256_XTS,
                                      0x18, bytes(16))
        with self.assertRaises(ValueError):
            crypto.derive_fscrypt_key(key, nonce, crypto.FSCRYPT_MODE_AES_256_XTS,
                                      0x0C)


class DefaultKeyReferenceTest(unittest.TestCase):
    def test_lba_dun_formula_and_overflow(self):
        self.assertEqual(crypto.dm_default_key_dun(
            0x28, 0x1000, 4096, 7), 0x20C)
        with self.assertRaises(ValueError):
            crypto.dm_default_key_dun((1 << 64) - 1, 1, 4096, 0)
        with self.assertRaises(ValueError):
            crypto.dm_default_key_dun(0, 0, 768, 0)

    def test_dm_default_key_encrypts_each_data_unit_by_lba(self):
        key = bytes(range(64))
        plain = bytes((index * 17 + 3) & 0xFF for index in range(8192))
        encrypted = crypto.dm_default_key_crypt(
            key, plain, relative_sector=8, iv_offset=0x1000,
            sector_size=4096, dun_start=7)
        self.assertNotEqual(encrypted[:4096], encrypted[4096:])
        self.assertEqual(crypto.dm_default_key_crypt(
            key, encrypted, relative_sector=8, iv_offset=0x1000,
            sector_size=4096, dun_start=7, decrypt=True), plain)
        with self.assertRaises(ValueError):
            crypto.dm_default_key_crypt(key, plain[:513], sector_size=4096)


if __name__ == "__main__":
    unittest.main()
