# SPDX-License-Identifier: LGPL-3.0-or-later
import struct
import unittest
import uuid
from native_state import collect_native_state, NativeStateError


class NativeStateTest(unittest.TestCase):
    base = 0xfffff80047000000
    process = 0xffffcd0100100000
    other = 0xffffcd0100200000

    def setUp(self):
        self.memory = {}
        header = bytearray(0x6000)
        header[:2] = b'MZ'
        struct.pack_into('<I', header, 60, 0x80)
        header[0x80:0x84] = b'PE\0\0'
        struct.pack_into('<H', header, 0x84, 0xaa64)
        struct.pack_into('<H', header, 0x94, 240)
        optional = 0x98
        struct.pack_into('<H', header, optional, 0x20b)
        struct.pack_into('<I', header, optional + 56, 0x143d000)
        struct.pack_into('<I', header, optional + 108, 16)
        struct.pack_into('<II', header, optional + 112 + 6 * 8, 0x4000, 28)
        codeview = b'RSDS' + uuid.UUID('7270b965-31b7-0be9-e87d-8aa1f9072813').bytes_le
        codeview += struct.pack('<I', 1) + b'ntkrnlmp.pdb\0'
        struct.pack_into('<III', header, 0x4000 + 12, 2, len(codeview), 0x5000)
        header[0x5000:0x5000 + len(codeview)] = codeview
        self.memory[self.base] = header
        head = self.base + 0xc16820
        self.memory[head] = bytearray(struct.pack('<QQ', self.process + 0x448, self.other + 0x448))
        for address, pid, name, following, previous in (
            (self.process, 4, b'System', self.other + 0x448, head),
            (self.other, 80, b'cmd.exe', head, self.process + 0x448),
        ):
            record = bytearray(0x600)
            struct.pack_into('<QQQ', record, 0x440, pid, following, previous)
            record[0x5a8:0x5a8 + len(name)] = name
            self.memory[address] = record
        self.memory[self.base + 0xc2e520] = bytearray(40)

    def read(self, address, size):
        for base, data in self.memory.items():
            if base <= address and address + size <= base + len(data):
                return bytes(data[address - base:address - base + size])
        raise OSError('unmapped diagnostic address')

    def test_validates_mapped_image_and_walks_real_list_links(self):
        state = collect_native_state(self.read, self.base + 0x203000)
        self.assertEqual(state['image']['base'], hex(self.base))
        self.assertEqual([(row['pid'], row['name']) for row in state['processes']], [(4, 'System'), (80, 'cmd.exe')])
        self.assertEqual(state['bugcheck'], ['0x0'] * 5)

    def test_unknown_guid_or_age_never_uses_private_offsets(self):
        for offset in (0x5004, 0x5014):
            with self.subTest(offset=offset):
                original = self.memory[self.base][offset]
                self.memory[self.base][offset] ^= 1
                with self.assertRaisesRegex(NativeStateError, 'CodeView identity'):
                    collect_native_state(self.read, self.base + 0x203000)
                self.memory[self.base][offset] = original

    def test_corrupt_links_are_rejected(self):
        struct.pack_into('<Q', self.memory[self.other], 0x450, 0)
        with self.assertRaisesRegex(NativeStateError, 'backlink'):
            collect_native_state(self.read, self.base + 0x203000)

    def test_a_cycle_or_wrong_system_identity_is_not_a_valid_process_snapshot(self):
        for corrupt in ('cycle', 'name'):
            with self.subTest(corrupt=corrupt):
                self.setUp()
                if corrupt == 'cycle':
                    struct.pack_into('<Q', self.memory[self.other], 0x448, self.other + 0x448)
                else:
                    self.memory[self.process][0x5a8:0x5ae] = b'Bogus!'
                with self.assertRaises(NativeStateError):
                    collect_native_state(self.read, self.base + 0x203000)


if __name__ == '__main__':
    unittest.main()
