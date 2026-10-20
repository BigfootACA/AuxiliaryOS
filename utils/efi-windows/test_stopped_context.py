# SPDX-License-Identifier: LGPL-3.0-or-later
import types
import unittest

from stopped_context import read_stopped_context


class StoppedContextTest(unittest.TestCase):
    def setUp(self):
        self.selected = None
        self.switches = []
        self.reads = []
        self.available = {2: 17}
        self.running = set()
        owner = self

        class DebuggerError(Exception):
            pass

        class CommandError(Exception):
            pass

        class Cpu:
            def __init__(self, number):
                self.num = number

            def switch(self):
                owner.switches.append(self.num)
                owner.selected = self

            def is_stopped(self):
                return self.num not in owner.running

        self.cpus = [Cpu(number) for number in range(1, 4)]
        self.selected = self.cpus[2]
        self.debugger = types.SimpleNamespace(
            error=DebuggerError, GdbError=CommandError, selected_thread=lambda: self.selected,
            selected_inferior=lambda: types.SimpleNamespace(threads=lambda: self.cpus),
        )

    def read(self):
        number = self.selected.num
        self.reads.append(number)
        if number not in self.available:
            raise self.debugger.error('kernel virtual address is unmapped')
        return self.available[number]

    def test_private_el2_map_falls_back_to_a_stopped_host_cpu(self):
        self.assertEqual(read_stopped_context(self.debugger, self.read), 17)
        self.assertEqual(self.reads, [3, 1, 2])
        self.assertEqual(self.switches, [3, 1, 2, 3])
        self.assertIs(self.selected, self.cpus[2])

    def test_readable_selected_cpu_never_tries_another_context(self):
        self.available[3] = 42
        self.assertEqual(read_stopped_context(self.debugger, self.read), 42)
        self.assertEqual(self.reads, [3])
        self.assertEqual(self.switches, [3, 3])

    def test_all_failures_report_each_context_and_restore_the_original(self):
        self.available.clear()
        with self.assertRaisesRegex(self.debugger.GdbError, 'CPU thread 3:.*CPU thread 1:.*CPU thread 2:'):
            read_stopped_context(self.debugger, self.read)
        self.assertIs(self.selected, self.cpus[2])

    def test_running_cpu_is_not_read_or_switched_to(self):
        self.running.add(1)
        self.assertEqual(read_stopped_context(self.debugger, self.read), 17)
        self.assertEqual(self.reads, [3, 2])
        self.assertNotIn(1, self.switches)

    def test_unexpected_callback_failure_is_not_retried_and_restores_context(self):
        def fail():
            self.reads.append(self.selected.num)
            raise RuntimeError('invalid capture implementation')

        with self.assertRaisesRegex(RuntimeError, 'invalid capture'):
            read_stopped_context(self.debugger, fail)
        self.assertEqual(self.reads, [3])
        self.assertIs(self.selected, self.cpus[2])

    def test_no_selected_cpu_is_an_explicit_failure(self):
        self.selected = None
        with self.assertRaisesRegex(self.debugger.GdbError, 'selected stopped CPU'):
            read_stopped_context(self.debugger, self.read)
        self.assertFalse(self.reads)
        self.assertFalse(self.switches)

    def test_all_running_cpus_report_failure_without_any_read(self):
        self.running.update((1, 2, 3))
        with self.assertRaisesRegex(self.debugger.GdbError, 'not stopped'):
            read_stopped_context(self.debugger, self.read)
        self.assertFalse(self.reads)
        self.assertEqual(self.switches, [3])

    def test_late_data_conversion_is_retried_before_leaving_its_context(self):
        def converted():
            value = self.read()
            if self.selected.num == 3:
                raise ValueError('lazy object became unreadable')
            return int(value)

        self.available[3] = 42
        self.assertEqual(read_stopped_context(self.debugger, converted), 17)
        self.assertEqual(self.reads, [3, 1, 2])
        self.assertIs(self.selected, self.cpus[2])


if __name__ == '__main__':
    unittest.main()
