# SPDX-License-Identifier: LGPL-3.0-or-later
import struct
import unittest
import uuid
from native_state import collect_current_thread, collect_native_bugcheck, collect_native_state, NativeStateError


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
        # Original ARM64 NT getters use PID+3f8, list+400 and name+560.
        # Assert object addresses too: a biased base can preserve PID/name.
        self.memory[head] = bytearray(struct.pack('<QQ', self.process + 0x400, self.other + 0x400))
        for address, pid, name, following, previous in (
            (self.process, 4, b'System', self.other + 0x400, head),
            (self.other, 80, b'cmd.exe', head, self.process + 0x400),
        ):
            record = bytearray(0x600)
            struct.pack_into('<QQQ', record, 0x3f8, pid, following, previous)
            record[0x560:0x560 + len(name)] = name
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
        self.assertEqual([row['address'] for row in state['processes']], [hex(self.process), hex(self.other)])
        self.assertEqual(state['bugcheck'], ['0x0'] * 5)

    def test_unknown_guid_or_age_never_uses_private_offsets(self):
        for offset in (0x5004, 0x5014):
            with self.subTest(offset=offset):
                original = self.memory[self.base][offset]
                self.memory[self.base][offset] ^= 1
                with self.assertRaisesRegex(NativeStateError, 'unsupported NT CodeView identity.*age.*private fields were not read'):
                    collect_native_state(self.read, self.base + 0x203000)
                self.memory[self.base][offset] = original

    def test_early_bugcheck_survives_an_uninitialized_process_list(self):
        del self.memory[self.base + 0xc16820]
        values = (0x50, 0xffff800040001000, 0, self.base + 0x1000, 2)
        self.memory[self.base + 0xc2e520] = bytearray(struct.pack('<QQQQQ', *values))
        state = collect_native_bugcheck(self.read, self.base + 0x203000)
        self.assertEqual(state['bugcheck'], [hex(value) for value in values])
        with self.assertRaises(OSError):
            collect_native_state(self.read, self.base + 0x203000)

    def test_bugcheck_requires_the_exact_image_identity(self):
        self.memory[self.base][0x5004] ^= 1
        with self.assertRaisesRegex(NativeStateError, 'unsupported NT CodeView identity'):
            collect_native_bugcheck(self.read, self.base + 0x203000)

    def test_absent_image_is_distinct_from_an_unsupported_identity(self):
        self.memory[self.base][:2] = b'XX'
        with self.assertRaisesRegex(NativeStateError, 'no mapped NT CodeView identity'):
            collect_native_state(self.read, self.base + 0x203000)

    def test_corrupt_links_are_rejected(self):
        struct.pack_into('<Q', self.memory[self.other], 0x408, 0)
        with self.assertRaisesRegex(NativeStateError, 'backlink'):
            collect_native_state(self.read, self.base + 0x203000)

    def test_a_cycle_or_wrong_system_identity_is_not_a_valid_process_snapshot(self):
        for corrupt in ('cycle', 'name'):
            with self.subTest(corrupt=corrupt):
                self.setUp()
                if corrupt == 'cycle':
                    struct.pack_into('<Q', self.memory[self.other], 0x400, self.other + 0x400)
                else:
                    self.memory[self.process][0x560:0x566] = b'Bogus!'
                with self.assertRaises(NativeStateError):
                    collect_native_state(self.read, self.base + 0x203000)


class CurrentThreadTest(unittest.TestCase):
    pcr = 0xffff800010000000
    thread = 0xffff800020000000

    def setUp(self):
        fixture = NativeStateTest()
        fixture.setUp()
        self.memory, self.read, self.other = fixture.memory, fixture.read, fixture.other
        self.state = collect_native_state(self.read, fixture.base + 0x203000)
        pcr = bytearray(0x1000)
        struct.pack_into('<Q', pcr, 0x988, self.thread)
        thread = bytearray(0x400)
        struct.pack_into('<Q', thread, 0xb0, self.other)
        struct.pack_into('<Q', thread, 0x240, fixture.process)
        struct.pack_into('<Q', thread, 0xe8, 0x2288000)
        self.memory[self.pcr], self.memory[self.thread] = pcr, thread
        self.idle = 0xffff800030000000
        self.memory[fixture.base + 0x1007478] = bytearray(struct.pack('<Q', self.idle))
        idle = bytearray(0x600)
        idle[0x560:0x564] = b'Idle'
        self.memory[self.idle] = idle

    def test_matches_the_running_thread_to_the_validated_process(self):
        state = collect_current_thread(self.read, self.state, self.pcr | 2, 0x2288000)
        self.assertEqual(state['process'], {'address': hex(self.other), 'pid': 80, 'name': 'cmd.exe'})
        self.assertEqual(state['thread'], hex(self.thread))
        self.assertEqual(state['teb'], '0x2288000')

    def test_rejects_false_pcr_unaligned_thread_and_unlisted_process(self):
        with self.assertRaisesRegex(NativeStateError, 'PCR'):
            collect_current_thread(self.read, self.state, 0x100000)
        for target, offset, value in ((self.pcr, 0x988, self.thread + 1), (self.thread, 0xb0, 0)):
            with self.subTest(offset=offset):
                original = bytes(self.memory[target][offset:offset + 8])
                struct.pack_into('<Q', self.memory[target], offset, value)
                with self.assertRaises(NativeStateError):
                    collect_current_thread(self.read, self.state, self.pcr)
                self.memory[target][offset:offset + 8] = original

    def test_el0_teb_must_match_the_running_context(self):
        observed = {}
        with self.assertRaisesRegex(NativeStateError, 'TEB'):
            collect_current_thread(self.read, self.state, self.pcr, 0x2289000, observed)
        self.assertEqual(observed['teb'], '0x2288000')

    def test_rejected_process_retains_raw_pointers_without_claiming_an_identity(self):
        unknown = self.thread + 0x2000
        struct.pack_into('<Q', self.memory[self.thread], 0xb0, unknown)
        observed = {}
        with self.assertRaisesRegex(NativeStateError, 'neither active'):
            collect_current_thread(self.read, self.state, self.pcr, observed=observed)
        self.assertEqual(observed, {
            'pcr': hex(self.pcr), 'thread': hex(self.thread), 'process': hex(unknown),
            'process_field': hex(self.thread + 0xb0),
            'teb': '0x2288000',
            'idle_symbol': hex(int(self.state['image']['base'], 16) + 0x1007478),
            'idle_process': hex(self.idle),
        })

    def test_inaccessible_thread_retains_only_the_pointers_read_before_failure(self):
        unmapped = self.thread + 0x1000
        struct.pack_into('<Q', self.memory[self.pcr], 0x988, unmapped)
        observed = {}
        with self.assertRaises(OSError):
            collect_current_thread(self.read, self.state, self.pcr, observed=observed)
        self.assertEqual(observed, {'pcr': hex(self.pcr), 'thread': hex(unmapped)})

    def test_idle_is_validated_through_its_own_exact_image_symbol(self):
        struct.pack_into('<Q', self.memory[self.thread], 0xb0, self.idle)
        struct.pack_into('<Q', self.memory[self.thread], 0xe8, 0)
        state = collect_current_thread(self.read, self.state, self.pcr | 2)
        self.assertEqual(state['process'], {'address': hex(self.idle), 'pid': 0, 'name': 'Idle'})
        self.assertEqual(state['teb'], '0x0')
        for offset, value in ((0x3f8, 8), (0x560, 0)):
            original = bytes(self.memory[self.idle][offset:offset + 8])
            struct.pack_into('<Q', self.memory[self.idle], offset, value)
            with self.subTest(offset=offset), self.assertRaises(NativeStateError):
                collect_current_thread(self.read, self.state, self.pcr)
            self.memory[self.idle][offset:offset + 8] = original

    def test_a_changed_process_identity_is_rejected(self):
        struct.pack_into('<Q', self.memory[self.other], 0x3f8, 84)
        with self.assertRaisesRegex(NativeStateError, 'PID'):
            collect_current_thread(self.read, self.state, self.pcr)

    def test_unknown_cpu_layout_never_reads_private_fields(self):
        self.state['image']['age'] += 1
        observed = {}

        def forbidden(*_):
            self.fail('unsupported CPU layout accessed guest memory')

        with self.assertRaisesRegex(NativeStateError, 'symbol layout'):
            collect_current_thread(forbidden, self.state, self.pcr, observed=observed)
        self.assertEqual(observed, {})


class ModernNativeStateTest(unittest.TestCase):
    def setUp(self):
        fixture = NativeStateTest()
        fixture.setUp()
        self.read, self.memory = fixture.read, fixture.memory
        self.base, self.process, self.other = fixture.base, fixture.process, fixture.other
        header = self.memory[self.base]
        header[0x5004:0x5014] = uuid.UUID('519f2d94-e56b-2d1b-0904-11bb997fe5af').bytes_le
        head = self.base + 0xf7e1c0
        self.memory[head] = bytearray(struct.pack('<QQ', self.process + 0x1c8, self.other + 0x1c8))
        for address, pid, name, following, previous in (
            (self.process, 4, b'System', self.other + 0x1c8, head),
            (self.other, 80, b'cmd.exe', head, self.process + 0x1c8),
        ):
            record = bytearray(0x600)
            struct.pack_into('<QQQ', record, 0x1c0, pid, following, previous)
            record[0x328:0x328 + len(name)] = name
            self.memory[address] = record
        del self.memory[self.base + 0xc16820]
        del self.memory[self.base + 0xc2e520]
        self.memory[self.base + 0xf9a880] = bytearray(40)

    def test_original_v4_identity_uses_its_distinct_object_offsets(self):
        state = collect_native_state(self.read, self.base + 0x203000)
        self.assertEqual(state['image']['guid'], '519f2d94-e56b-2d1b-0904-11bb997fe5af')
        self.assertEqual(state['image']['age'], 1)
        self.assertEqual(state['processes'], [
            {'address': hex(self.process), 'pid': 4, 'name': 'System'},
            {'address': hex(self.other), 'pid': 80, 'name': 'cmd.exe'},
        ])
        self.assertEqual(state['bugcheck'], ['0x0'] * 5)

    def test_public_pdb_container_age_is_not_the_mapped_image_age(self):
        struct.pack_into('<I', self.memory[self.base], 0x5014, 6)
        with self.assertRaisesRegex(NativeStateError, 'unsupported.*519f2d94.*age 6'):
            collect_native_state(self.read, self.base + 0x203000)

    def test_modern_thread_and_idle_use_the_exact_images_symbol(self):
        state = collect_native_state(self.read, self.base + 0x203000)
        pcr, thread, idle = 0xffff800010000000, 0xffff800020000000, 0xffff800030000000
        self.memory[pcr + 0x988] = bytearray(struct.pack('<Q', thread))
        self.memory[thread + 0xb0] = bytearray(struct.pack('<Q', self.other))
        self.memory[thread + 0xe8] = bytearray(struct.pack('<Q', 0x2288000))
        running = collect_current_thread(self.read, state, pcr | 3, 0x2288000)
        self.assertEqual(running['process']['address'], hex(self.other))
        self.memory[thread + 0xb0] = bytearray(struct.pack('<Q', idle))
        self.memory[self.base + 0x100dcc8] = bytearray(struct.pack('<Q', idle))
        record = bytearray(0x600)
        record[0x328:0x32c] = b'Idle'
        self.memory[idle] = record
        running = collect_current_thread(self.read, state, pcr | 3)
        self.assertEqual(running['process'], {'address': hex(idle), 'pid': 0, 'name': 'Idle'})


if __name__ == '__main__':
    unittest.main()
