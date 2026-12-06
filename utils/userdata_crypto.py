#!/usr/bin/env python3
"""Reference primitives for the synthetic fscrypt/default-key fixtures."""

import hashlib
import hmac
import struct

try:
    from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
except ImportError:
    Cipher = algorithms = modes = None


FSCRYPT_MODE_AES_256_XTS = 1
FSCRYPT_MODE_AES_256_CTS = 4
FSCRYPT_POLICY_FLAG_DIRECT_KEY = 0x04
FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64 = 0x08
FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32 = 0x10

HKDF_CONTEXT_KEY_IDENTIFIER_FOR_RAW_KEY = 1
HKDF_CONTEXT_PER_FILE_ENC_KEY = 2
HKDF_CONTEXT_DIRECT_KEY = 3
HKDF_CONTEXT_IV_INO_LBLK_64_KEY = 4
HKDF_CONTEXT_DIRHASH_KEY = 5
HKDF_CONTEXT_IV_INO_LBLK_32_KEY = 6
HKDF_CONTEXT_INODE_HASH_KEY = 7

_AES_SBOX = bytes.fromhex(
    "637c777bf26b6fc53001672bfed7ab76ca82c97dfa5947f0add4a2af9ca472c0"
    "b7fd9326363ff7cc34a5e5f171d8311504c723c31896059a071280e2eb27b275"
    "09832c1a1b6e5aa0523bd6b329e32f8453d100ed20fcb15b6acbbe394a4c58cf"
    "d0efaafb434d338545f9027f503c9fa851a3408f929d38f5bcb6da2110fff3d2"
    "cd0c13ec5f974417c4a77e3d645d197360814fdc222a908846eeb814de5e0bdb"
    "e0323a0a4906245cc2d3ac629195e479e7c8376d8dd54ea96c56f4ea657aae08"
    "ba78252e1ca6b4c6e8dd741f4bbd8b8a703eb5664803f60e613557b986c11d9e"
    "e1f8981169d98e949b1e87e9ce5528df8ca1890dbfe6426841992d0fb054bb16"
)
def _make_inverse_sbox():
    inverse = bytearray(256)
    for value, substituted in enumerate(_AES_SBOX):
        inverse[substituted] = value
    return bytes(inverse)


_AES_INV_SBOX = _make_inverse_sbox()
_AES_RCON = (0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80,
             0x1B, 0x36, 0x6C, 0xD8, 0xAB, 0x4D)


def _aes_xtime(value):
    return ((value << 1) ^ (0x11B if value & 0x80 else 0)) & 0xFF


def _aes_mul(left, right):
    result = 0
    while right:
        if right & 1:
            result ^= left
        left = _aes_xtime(left)
        right >>= 1
    return result


def _xor(left, right):
    return bytes(a ^ b for a, b in zip(left, right))


class _AES256:
    def __init__(self, key, use_cryptography=True):
        if len(key) != 32:
            raise ValueError("AES-256 key must be 32 bytes")
        self._key = bytes(key)
        self._backend = bool(use_cryptography and Cipher is not None)
        if self._backend:
            self._enc = Cipher(algorithms.AES(self._key), modes.ECB()).encryptor()
            self._dec = Cipher(algorithms.AES(self._key), modes.ECB()).decryptor()
        else:
            self._round_keys = self._expand_key(self._key)

    @staticmethod
    def _expand_key(key):
        words = [list(key[offset:offset + 4]) for offset in range(0, 32, 4)]
        for index in range(8, 60):
            word = words[index - 1][:]
            if index % 8 == 0:
                word = word[1:] + word[:1]
                word = [_AES_SBOX[value] for value in word]
                word[0] ^= _AES_RCON[index // 8 - 1]
            elif index % 8 == 4:
                word = [_AES_SBOX[value] for value in word]
            words.append([a ^ b for a, b in zip(words[index - 8], word)])
        return tuple(bytes(sum(words[index:index + 4], []))
                     for index in range(0, 60, 4))

    def encrypt_block(self, block):
        if len(block) != 16:
            raise ValueError("AES block must be 16 bytes")
        if self._backend:
            return self._enc.update(block)
        state = bytearray(_xor(block, self._round_keys[0]))
        for round_index in range(1, 14):
            state[:] = (_AES_SBOX[value] for value in state)
            self._shift_rows(state)
            self._mix_columns(state)
            self._add_round_key(state, self._round_keys[round_index])
        state[:] = (_AES_SBOX[value] for value in state)
        self._shift_rows(state)
        self._add_round_key(state, self._round_keys[14])
        return bytes(state)

    def decrypt_block(self, block):
        if len(block) != 16:
            raise ValueError("AES block must be 16 bytes")
        if self._backend:
            return self._dec.update(block)
        state = bytearray(_xor(block, self._round_keys[14]))
        for round_index in range(13, 0, -1):
            self._shift_rows(state, inverse=True)
            state[:] = (_AES_INV_SBOX[value] for value in state)
            self._add_round_key(state, self._round_keys[round_index])
            self._inv_mix_columns(state)
        self._shift_rows(state, inverse=True)
        state[:] = (_AES_INV_SBOX[value] for value in state)
        self._add_round_key(state, self._round_keys[0])
        return bytes(state)

    @staticmethod
    def _add_round_key(state, key):
        for index, value in enumerate(key):
            state[index] ^= value

    @staticmethod
    def _shift_rows(state, inverse=False):
        old = state[:]
        for row in range(4):
            for column in range(4):
                source_column = (column - row if inverse else column + row) % 4
                state[column * 4 + row] = old[source_column * 4 + row]

    @staticmethod
    def _mix_columns(state):
        for offset in range(0, 16, 4):
            a, b, c, d = state[offset:offset + 4]
            total = a ^ b ^ c ^ d
            state[offset] = a ^ total ^ _aes_xtime(a ^ b)
            state[offset + 1] = b ^ total ^ _aes_xtime(b ^ c)
            state[offset + 2] = c ^ total ^ _aes_xtime(c ^ d)
            state[offset + 3] = d ^ total ^ _aes_xtime(d ^ a)

    @staticmethod
    def _inv_mix_columns(state):
        for offset in range(0, 16, 4):
            a, b, c, d = state[offset:offset + 4]
            state[offset] = (_aes_mul(a, 14) ^ _aes_mul(b, 11) ^
                             _aes_mul(c, 13) ^ _aes_mul(d, 9))
            state[offset + 1] = (_aes_mul(a, 9) ^ _aes_mul(b, 14) ^
                                 _aes_mul(c, 11) ^ _aes_mul(d, 13))
            state[offset + 2] = (_aes_mul(a, 13) ^ _aes_mul(b, 9) ^
                                 _aes_mul(c, 14) ^ _aes_mul(d, 11))
            state[offset + 3] = (_aes_mul(a, 11) ^ _aes_mul(b, 13) ^
                                 _aes_mul(c, 9) ^ _aes_mul(d, 14))


def _xts_multiply_alpha(tweak):
    result = bytearray(16)
    carry = 0
    for index, value in enumerate(tweak):
        result[index] = ((value << 1) & 0xFF) | carry
        carry = value >> 7
    if carry:
        result[0] ^= 0x87
    return bytes(result)


def _xts_crypt_python(key, tweak_input, data, decrypt):
    data_key = _AES256(key[:32], use_cryptography=False)
    tweak_key = _AES256(key[32:], use_cryptography=False)
    tweak = tweak_key.encrypt_block(tweak_input)
    output = bytearray()
    full_blocks, partial = divmod(len(data), 16)
    normal_blocks = full_blocks - 1 if partial else full_blocks
    for index in range(normal_blocks):
        block = data[index * 16:index * 16 + 16]
        mixed = _xor(block, tweak)
        transformed = (data_key.decrypt_block(mixed) if decrypt else
                       data_key.encrypt_block(mixed))
        output.extend(_xor(transformed, tweak))
        tweak = _xts_multiply_alpha(tweak)
    if partial:
        offset = normal_blocks * 16
        block = data[offset:offset + 16]
        tail = data[offset + 16:]
        next_tweak = _xts_multiply_alpha(tweak)
        if decrypt:
            intermediate = _xor(data_key.decrypt_block(_xor(block, next_tweak)),
                                next_tweak)
            stolen = tail + intermediate[partial:]
            plain_block = _xor(data_key.decrypt_block(_xor(stolen, tweak)), tweak)
            output.extend(plain_block)
            output.extend(intermediate[:partial])
        else:
            cc = _xor(data_key.encrypt_block(_xor(block, tweak)), tweak)
            output.extend(_xor(data_key.encrypt_block(_xor(tail + cc[partial:],
                                                           next_tweak)),
                               next_tweak))
            output.extend(cc[:partial])
    return bytes(output)


def aes256_xts_crypt(key, dun, data, decrypt=False):
    """Encrypt or decrypt one XTS data unit; DUN bytes use little endian."""
    key = bytes(key)
    data = bytes(data)
    if len(key) != 64:
        raise ValueError("AES-256-XTS key must be 64 bytes")
    if len(data) < 16:
        raise ValueError("XTS data unit must be at least 16 bytes")
    if isinstance(dun, int):
        if dun < 0 or dun >= 1 << 128:
            raise ValueError("DUN out of range")
        tweak = dun.to_bytes(16, "little")
    else:
        tweak = bytes(dun)
        if len(tweak) != 16:
            raise ValueError("XTS tweak must be 16 bytes")
    if Cipher is not None:
        cipher = Cipher(algorithms.AES(key), modes.XTS(tweak))
        context = cipher.decryptor() if decrypt else cipher.encryptor()
        return context.update(data) + context.finalize()
    return _xts_crypt_python(key, tweak, data, decrypt)


def _cbc_encrypt_block(aes, block, chain):
    return aes.encrypt_block(_xor(block, chain))


def _cbc_decrypt_block(aes, block, chain):
    return _xor(aes.decrypt_block(block), chain)


def aes256_cts_cbc_crypt(key, iv, data, decrypt=False):
    """AES-256 CBC-CTS matching Linux cts(cbc(aes)) (CS3 ordering)."""
    key = bytes(key)
    iv = bytes(iv)
    data = bytes(data)
    if len(key) != 32:
        raise ValueError("AES-256-CBC-CTS key must be 32 bytes")
    if len(iv) != 16:
        raise ValueError("CBC IV must be 16 bytes")
    if len(data) < 16:
        raise ValueError("CBC-CTS input must be at least 16 bytes")
    aes = _AES256(key)
    full_blocks, partial = divmod(len(data), 16)
    if not partial:
        blocks = [data[index:index + 16]
                  for index in range(0, len(data), 16)]
        if decrypt:
            if full_blocks > 1:
                blocks[-2], blocks[-1] = blocks[-1], blocks[-2]
            result = bytearray()
            chain = iv
            for block in blocks:
                result.extend(_cbc_decrypt_block(aes, block, chain))
                chain = block
            return bytes(result)
        result = []
        chain = iv
        for block in blocks:
            chain = _cbc_encrypt_block(aes, block, chain)
            result.append(chain)
        if full_blocks > 1:
            result[-2], result[-1] = result[-1], result[-2]
        return b"".join(result)

    prefix_blocks = full_blocks - 1
    prefix = []
    chain = iv
    for index in range(prefix_blocks):
        block = data[index * 16:index * 16 + 16]
        if decrypt:
            prefix.append(_cbc_decrypt_block(aes, block, chain))
            chain = block
        else:
            chain = _cbc_encrypt_block(aes, block, chain)
            prefix.append(chain)
    offset = prefix_blocks * 16
    block = data[offset:offset + 16]
    tail = data[offset + 16:]
    if decrypt:
        partial_plain_xor = aes.decrypt_block(block)
        previous_cipher = tail + partial_plain_xor[partial:]
        partial_plain = _xor(partial_plain_xor[:partial], previous_cipher[:partial])
        previous_plain = _cbc_decrypt_block(aes, previous_cipher, chain)
        return b"".join(prefix) + previous_plain + partial_plain
    previous_cipher = _cbc_encrypt_block(aes, block, chain)
    padded_tail = tail + bytes(16 - partial)
    last_cipher = _cbc_encrypt_block(aes, padded_tail, previous_cipher)
    return b"".join(prefix) + last_cipher + previous_cipher[:partial]


def hkdf_sha512(master_key, context, info, length):
    """fscrypt HKDF-SHA512: zero salt and Linux's fscrypt info prefix."""
    master_key = bytes(master_key)
    info = bytes(info)
    if not master_key:
        raise ValueError("master key must not be empty")
    if not 1 <= context <= 255:
        raise ValueError("HKDF context must fit in one nonzero byte")
    if not 0 <= length <= 255 * hashlib.sha512().digest_size:
        raise ValueError("HKDF output length out of range")
    salt = bytes(hashlib.sha512().digest_size)
    prk = hmac.new(salt, master_key, hashlib.sha512).digest()
    expanded_info = b"fscrypt\0" + bytes((context,)) + info
    output = bytearray()
    previous = b""
    counter = 1
    while len(output) < length:
        previous = hmac.new(prk, previous + expanded_info +
                            bytes((counter,)), hashlib.sha512).digest()
        output.extend(previous)
        counter += 1
    return bytes(output[:length])


def _validate_policy_flags(flags):
    known = 0x03 | FSCRYPT_POLICY_FLAG_DIRECT_KEY | \
        FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64 | FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32
    if flags & ~known:
        raise ValueError("unsupported fscrypt policy flags")
    iv_flags = flags & (FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64 |
                        FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32)
    if iv_flags == (FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64 |
                    FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32):
        raise ValueError("IV_INO_LBLK flags are mutually exclusive")
    if iv_flags and flags & FSCRYPT_POLICY_FLAG_DIRECT_KEY:
        raise ValueError("DIRECT_KEY cannot combine with IV_INO_LBLK")


def derive_fscrypt_key(master_key, nonce, mode, flags=0, filesystem_uuid=None):
    """Derive the v2 AES mode key using Linux fs/crypto/keysetup.c labels."""
    nonce = bytes(nonce)
    if len(nonce) != 16:
        raise ValueError("fscrypt inode nonce must be 16 bytes")
    if mode not in (FSCRYPT_MODE_AES_256_XTS, FSCRYPT_MODE_AES_256_CTS):
        raise ValueError("only AES-256-XTS and AES-256-CTS are supported")
    if len(master_key) < 32:
        raise ValueError("fscrypt v2 master key must be at least 32 bytes")
    _validate_policy_flags(flags)
    if flags & FSCRYPT_POLICY_FLAG_DIRECT_KEY:
        return hkdf_sha512(master_key, HKDF_CONTEXT_DIRECT_KEY,
                           bytes((mode,)), 64 if mode == FSCRYPT_MODE_AES_256_XTS else 32)
    if flags & FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64:
        context = HKDF_CONTEXT_IV_INO_LBLK_64_KEY
    elif flags & FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32:
        context = HKDF_CONTEXT_IV_INO_LBLK_32_KEY
    else:
        return hkdf_sha512(master_key, HKDF_CONTEXT_PER_FILE_ENC_KEY,
                           nonce, 64 if mode == FSCRYPT_MODE_AES_256_XTS else 32)
    if filesystem_uuid is None or len(filesystem_uuid) != 16:
        raise ValueError("IV_INO_LBLK requires a 16-byte filesystem UUID")
    return hkdf_sha512(master_key, context,
                       bytes((mode,)) + bytes(filesystem_uuid),
                       64 if mode == FSCRYPT_MODE_AES_256_XTS else 32)


def derive_dirhash_key(master_key, nonce):
    nonce = bytes(nonce)
    if len(nonce) != 16:
        raise ValueError("fscrypt inode nonce must be 16 bytes")
    return hkdf_sha512(master_key, HKDF_CONTEXT_DIRHASH_KEY, nonce, 16)


def derive_inode_hash_key(master_key):
    return hkdf_sha512(master_key, HKDF_CONTEXT_INODE_HASH_KEY, b"", 16)


def siphash24(key, message):
    """SipHash-2-4 returning the unsigned 64-bit result."""
    key = bytes(key)
    message = bytes(message)
    if len(key) != 16:
        raise ValueError("SipHash key must be 16 bytes")
    k0, k1 = struct.unpack("<QQ", key)
    v0 = 0x736F6D6570736575 ^ k0
    v1 = 0x646F72616E646F6D ^ k1
    v2 = 0x6C7967656E657261 ^ k0
    v3 = 0x7465646279746573 ^ k1

    def round_once(v0, v1, v2, v3):
        v0 = (v0 + v1) & 0xFFFFFFFFFFFFFFFF
        v1 = ((v1 << 13) | (v1 >> 51)) & 0xFFFFFFFFFFFFFFFF
        v1 ^= v0
        v0 = ((v0 << 32) | (v0 >> 32)) & 0xFFFFFFFFFFFFFFFF
        v2 = (v2 + v3) & 0xFFFFFFFFFFFFFFFF
        v3 = ((v3 << 16) | (v3 >> 48)) & 0xFFFFFFFFFFFFFFFF
        v3 ^= v2
        v0 = (v0 + v3) & 0xFFFFFFFFFFFFFFFF
        v3 = ((v3 << 21) | (v3 >> 43)) & 0xFFFFFFFFFFFFFFFF
        v3 ^= v0
        v2 = (v2 + v1) & 0xFFFFFFFFFFFFFFFF
        v1 = ((v1 << 17) | (v1 >> 47)) & 0xFFFFFFFFFFFFFFFF
        v1 ^= v2
        v2 = ((v2 << 32) | (v2 >> 32)) & 0xFFFFFFFFFFFFFFFF
        return v0, v1, v2, v3

    end = len(message) - len(message) % 8
    for offset in range(0, end, 8):
        word = struct.unpack_from("<Q", message, offset)[0]
        v3 ^= word
        v0, v1, v2, v3 = round_once(v0, v1, v2, v3)
        v0, v1, v2, v3 = round_once(v0, v1, v2, v3)
        v0 ^= word
    tail = int.from_bytes(message[end:], "little") | (len(message) << 56)
    v3 ^= tail
    v0, v1, v2, v3 = round_once(v0, v1, v2, v3)
    v0, v1, v2, v3 = round_once(v0, v1, v2, v3)
    v0 ^= tail
    v2 ^= 0xFF
    for _ in range(4):
        v0, v1, v2, v3 = round_once(v0, v1, v2, v3)
    return v0 ^ v1 ^ v2 ^ v3


def fscrypt_iv(inode_number, data_unit_index, flags=0, nonce=None,
               inode_hash_key=None):
    """Build the 16-byte little-endian AES IV used by Linux fscrypt."""
    _validate_policy_flags(flags)
    if not 0 <= data_unit_index < 1 << 64:
        raise ValueError("data-unit index out of range")
    nonce = bytes(nonce or bytes(16))
    if len(nonce) != 16:
        raise ValueError("fscrypt inode nonce must be 16 bytes")
    if flags & FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64:
        if inode_number > 0xFFFFFFFF or data_unit_index > 0xFFFFFFFF:
            raise ValueError("IV_INO_LBLK_64 inode and index must fit in 32 bits")
        value = (inode_number << 32) | data_unit_index
        return struct.pack("<Q", value) + bytes(8)
    if flags & FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32:
        if inode_number > 0xFFFFFFFF or data_unit_index > 0xFFFFFFFF:
            raise ValueError("IV_INO_LBLK_32 inode and index must fit in 32 bits")
        if inode_hash_key is None:
            raise ValueError("IV_INO_LBLK_32 requires the inode hash key")
        hashed_inode = siphash24(inode_hash_key, struct.pack("<Q", inode_number))
        value = (hashed_inode + data_unit_index) & 0xFFFFFFFF
        return struct.pack("<I", value) + bytes(12)
    if flags & FSCRYPT_POLICY_FLAG_DIRECT_KEY:
        return struct.pack("<Q", data_unit_index) + nonce[:8]
    return struct.pack("<Q", data_unit_index) + bytes(8)


def fscrypt_crypt_file_unit(master_key, nonce, inode_number, data_unit_index,
                            data, flags=0, filesystem_uuid=None, decrypt=False,
                            inode_hash_key=None):
    key = derive_fscrypt_key(master_key, nonce, FSCRYPT_MODE_AES_256_XTS,
                             flags, filesystem_uuid)
    iv = fscrypt_iv(inode_number, data_unit_index, flags, nonce, inode_hash_key)
    return aes256_xts_crypt(key, iv, data, decrypt=decrypt)


def fscrypt_encrypt_filename(master_key, nonce, inode_number, name, flags=0,
                             filesystem_uuid=None, pad_to=None):
    name = bytes(name)
    if not name or b"\0" in name:
        raise ValueError("filename must be nonempty and contain no NUL")
    padding = 4 << (flags & 0x03) if pad_to is None else pad_to
    if padding not in (4, 8, 16, 32):
        raise ValueError("filename padding must be 4, 8, 16, or 32")
    length = max(len(name), 16)
    length = (length + padding - 1) // padding * padding
    if length > 255:
        raise ValueError("padded filename exceeds NAME_MAX")
    plain = name + bytes(length - len(name))
    key = derive_fscrypt_key(master_key, nonce, FSCRYPT_MODE_AES_256_CTS,
                             flags, filesystem_uuid)
    iv = fscrypt_iv(inode_number, 0, flags, nonce)
    return aes256_cts_cbc_crypt(key, iv, plain)


def fscrypt_decrypt_filename(master_key, nonce, inode_number, ciphertext,
                             flags=0, filesystem_uuid=None):
    key = derive_fscrypt_key(master_key, nonce, FSCRYPT_MODE_AES_256_CTS,
                             flags, filesystem_uuid)
    iv = fscrypt_iv(inode_number, 0, flags, nonce)
    plain = aes256_cts_cbc_crypt(key, iv, ciphertext, decrypt=True)
    return plain.split(b"\0", 1)[0]


def dm_default_key_dun(relative_sector, iv_offset, sector_size, dun_start):
    """Calculate the frozen P0 default-key DUN for a target-relative LBA."""
    values = (relative_sector, iv_offset, dun_start)
    if any(not isinstance(value, int) or value < 0 or value >= 1 << 64
           for value in values):
        raise ValueError("DUN fields must be unsigned 64-bit integers")
    if sector_size not in (512, 1024, 2048, 4096):
        raise ValueError("unsupported default-key sector size")
    if relative_sector + iv_offset >= 1 << 64:
        raise ValueError("default-key sector addition overflows")
    dun = dun_start + (iv_offset + relative_sector) // (sector_size // 512)
    if dun >= 1 << 64:
        raise ValueError("default-key DUN overflows")
    return dun


def dm_default_key_crypt(key, data, relative_sector=0, iv_offset=0,
                         sector_size=4096, dun_start=0, decrypt=False):
    data = bytes(data)
    if len(data) % sector_size:
        raise ValueError("default-key input must align to sector_size")
    output = bytearray()
    for offset in range(0, len(data), sector_size):
        sector = relative_sector + offset // 512
        dun = dm_default_key_dun(sector, iv_offset, sector_size, dun_start)
        output.extend(aes256_xts_crypt(key, dun, data[offset:offset + sector_size],
                                       decrypt=decrypt))
    return bytes(output)
