# SPDX-License-Identifier: LGPL-3.0-or-later
import importlib.util
from pathlib import Path
import unittest


spec = importlib.util.spec_from_file_location('exit_report', Path(__file__).with_name('exit-report.py'))
report = importlib.util.module_from_spec(spec)
spec.loader.exec_module(report)
DIGEST = '0' * 64


def capture(rows, traps=1, full=1, *, measured=1, invalid=0, overflow=0, errors=0, version=1):
    scope = '# at_fault_scope\thardware AT results before client policy\n' if version == 2 else ''
    return (
        f'# format\tarm64-exit-v{version}\n# elf_sha256\t' + DIGEST + '\n# scope\tauthenticated native EL2 exits\n' + scope +
        f'# measured\t{measured}\n# stopped\t0\n# invalid\t{invalid}\n# cpus\t1\n'
        f'S\t0\t{traps}\t{full}\t{overflow}\t0\t{errors}\n' + rows
    )


class ExitReportTest(unittest.TestCase):
    def test_actual_sys64_counts_keep_read_direction_and_remove_rt(self):
        profile = report.parse_profile(capture('B\t0\t0x2121\t0x62311002\t0x40000000\t1\t1\n'), DIGEST)
        self.assertEqual(report.operation(report.SYNC, 0x62311002), 'MSR SP_EL1')
        self.assertEqual(report.operation(report.SYNC, 0x62311003), 'MRS SP_EL1')
        self.assertEqual(profile[1][0], (1, 1, 0, 0, 0))

    def test_fast_traps_are_distinct_from_full_exits(self):
        profile = report.parse_profile(capture('B\t0\t0x2121\t0x62353401\t0x40000000\t1\t0\n', full=0), DIGEST)
        self.assertEqual(next(iter(profile[2].values())), (1, 0))

    def test_system_instructions_are_not_reported_as_register_writes(self):
        self.assertEqual(report.operation(report.SYNC, 0x62111c10), 'AT S1E2R')
        self.assertEqual(report.operation(report.SYNC, 0x62131c10), 'AT S1E2W')
        self.assertEqual(report.operation(report.SYNC, 0x62101c02), 'SYS S1_0_C7_C1_0')

    def test_async_vectors_have_no_synchronous_operation(self):
        profile = report.parse_profile(capture('B\t0\t0x2122\t0x0\t0x40000000\t1\t1\n'), DIGEST)
        self.assertEqual(report.operation(report.IRQ, 0), 'IRQ')
        self.assertIsNotNone(profile)
        with self.assertRaisesRegex(ValueError, 'stale asynchronous'):
            report.parse_profile(capture('B\t0\t0x2122\t0x62311000\t0x40000000\t1\t1\n'), DIGEST)

    def test_missing_buckets_or_more_full_exits_are_rejected(self):
        for row in ('', 'B\t0\t0x2121\t0x62311000\t0x40000000\t1\t2\n'):
            with self.subTest(row=row), self.assertRaises(ValueError):
                report.parse_profile(capture(row), DIGEST)

    def test_invalid_register_reads_overflow_and_wrong_elf_fail(self):
        row = 'B\t0\t0x2121\t0x62311000\t0x40000000\t1\t1\n'
        for options in ({'invalid': 1}, {'errors': 1}, {'traps': 2, 'overflow': 1}):
            with self.subTest(options=options), self.assertRaises(ValueError):
                report.parse_profile(capture(row, **options), DIGEST)
        with self.assertRaisesRegex(ValueError, 'reference ELF'):
            report.parse_profile(capture(row), '1' * 64)

    def test_duplicate_cpu_bucket_and_metadata_fail(self):
        row = 'B\t0\t0x2121\t0x62311000\t0x40000000\t1\t1\n'
        for extra in (row, 'S\t0\t1\t1\t0\t0\t0\n', '# cpus\t1\n'):
            with self.subTest(extra=extra), self.assertRaises(ValueError):
                report.parse_profile(capture(row) + extra, DIGEST)

    def test_unmarked_preflight_is_excluded_but_cannot_contain_counts(self):
        self.assertIsNone(report.parse_profile(capture('', traps=0, full=0, measured=0), DIGEST))
        with self.assertRaises(ValueError):
            report.parse_profile(capture('B\t0\t0x2121\t0x62311000\t0x40000000\t1\t1\n', measured=0), DIGEST)

    def test_sys64_rt_unaligned_pc_missing_cpu_and_unknown_rows_fail(self):
        for row in (
            'B\t0\t0x2121\t0x62311020\t0x40000000\t1\t1\n',
            'B\t0\t0x2121\t0x62311000\t0x40000001\t1\t1\n',
            'B\t1\t0x2121\t0x62311000\t0x40000000\t1\t1\n',
            'Q\t0\n',
        ):
            with self.subTest(row=row), self.assertRaises(ValueError):
                report.parse_profile(capture(row), DIGEST)

    def test_at_faults_distinguish_local_s1_s2_table_walk_and_s2_final(self):
        row = 'B\t0\t0x2121\t0x62111c10\t0x40000000\t3\t3\n'
        faults = 'A\t0\tS1\t7\t0\t0\t1\nA\t0\tS1\t7\t1\t1\t1\nA\t0\tS12\t15\t1\t0\t1\n'
        profile = report.parse_profile(capture(row + faults, traps=3, full=3, version=2), DIGEST)
        self.assertEqual(profile[3], {(0, 'S1', 7, 0, 0): 1, (0, 'S1', 7, 1, 1): 1, (0, 'S12', 15, 1, 0): 1})
        with self.assertRaisesRegex(ValueError, 'legacy'):
            report.parse_profile(capture(row + faults, traps=3, full=3), DIGEST)

    def test_at_faults_reject_impossible_fields_missing_scope_and_excess_counts(self):
        row = 'B\t0\t0x2121\t0x62111c10\t0x40000000\t1\t1\n'
        for fault in (
            'A\t0\tS1\t7\t0\t1\t1\n', 'A\t0\tS1\t64\t0\t0\t1\n',
            'A\t0\tS1\t7\t0\t0\t2\n', 'A\t0\tS1\t7\t0\t0\t0\n',
            'A\t1\tS1\t7\t0\t0\t1\n', 'A\t0\tBAD\t7\t0\t0\t1\n',
        ):
            with self.subTest(fault=fault), self.assertRaises(ValueError):
                report.parse_profile(capture(row + fault, version=2), DIGEST)
        text = capture(row, version=2).replace('# at_fault_scope\thardware AT results before client policy\n', '')
        with self.assertRaisesRegex(ValueError, 'scope'):
            report.parse_profile(text, DIGEST)

    def test_calibration_distinguishes_known_fast_and_slow_paths(self):
        names = ('native_nv_read_tpidr_x0', 'native_nv_read_tpidr_xzr', 'native_nv_write_lower_vbar',
                 'native_nv_read_lower_vbar', 'native_nv_write_lower_sctlr')
        syndromes = (0x62353401, 0x62353401, 0x62303000, 0x62303001, 0x62300400)
        addresses = {name: 0x18000000 + index * 12 for index, name in enumerate(names)}
        counts = ((1, 0), (1, 0), (2, 2), (2, 2), (1, 1))
        rows = ''.join(f'B\t0\t0x2121\t{esr:#x}\t{addresses[name]:#x}\t{counts[index][0]}\t{counts[index][1]}\n'
                       for index, (name, esr) in enumerate(zip(names, syndromes)))
        rows += 'B\t0\t0x2121\t0x62111c10\t0x10000000\t6\t6\n'
        rows += ''.join(f'A\t0\t{stage}\t{fst}\t{second}\t{walk}\t1\n' for stage, fst, second, walk in (
            ('S1', 15, 0, 0), ('S1', 11, 0, 0), ('S1', 7, 0, 0),
            ('S1', 7, 1, 1), ('S12', 15, 1, 0), ('S12', 7, 1, 0),
        ))
        profile = report.parse_profile(capture(rows, traps=13, full=11, version=2), DIGEST)
        report.calibrate(profile, addresses)
        key = next(iter(profile[2]))
        profile[2][key] = (1, 1)
        with self.assertRaisesRegex(ValueError, 'wrong actual'):
            report.calibrate(profile, addresses)


if __name__ == '__main__':
    unittest.main()
