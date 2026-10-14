#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Real process and QMP coverage for test-runner exit cleanup."""

import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest

TOOLS = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('qemu_test_cleanup', TOOLS / 'qemu-test-cleanup.py')
cleanup = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cleanup)


class ProcessCleanup(unittest.TestCase):
    def setUp(self):
        self.qemu = shutil.which('qemu-system-aarch64')
        if not self.qemu:
            self.skipTest('QEMU is required for real process ownership checks')
        output = Path(os.environ.get('O', TOOLS.parent / 'build-agent2')).resolve()
        output.mkdir(parents=True, exist_ok=True)
        self.temporary = tempfile.TemporaryDirectory(prefix='qemu-cleanup.', dir=output)
        self.directory = Path(self.temporary.name)
        self.pidfile = self.directory / 'qemu.pid'
        self.qmp = self.directory / 'qmp.sock'
        self.guests = []
        self.controllers = []

    def tearDown(self):
        if self.pidfile.exists():
            pid = int(self.pidfile.read_text())
            info = cleanup.process_info(pid)
            if info and Path(os.fsdecode(info[3][0])).name.startswith('qemu-system-'):
                if str(self.pidfile).encode() in info[3]:
                    os.kill(pid, 15)
        for pid in self.controllers:
            info = cleanup.process_info(pid)
            if info and b'cleanup-child-fixture' in info[3]:
                os.kill(pid, 15)
        for guest in self.guests:
            if guest.poll() is None:
                guest.terminate()
                guest.wait(timeout=3)
        self.temporary.cleanup()

    def command(self, monitor=True):
        command = [self.qemu, '-machine', 'none', '-accel', 'tcg', '-cpu', 'cortex-a53',
                   '-S', '-m', '16M', '-nodefaults', '-display', 'none', '-monitor', 'none',
                   '-pidfile', str(self.pidfile)]
        if monitor:
            command += ['-qmp', f'unix:{self.qmp},server=on,wait=off']
        return command

    def start_guest(self, monitor=True):
        guest = subprocess.Popen(self.command(monitor), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.guests.append(guest)
        deadline = time.monotonic() + 3
        while not self.pidfile.exists() or (monitor and not self.qmp.exists()):
            if guest.poll() is not None or time.monotonic() > deadline:
                self.fail('QEMU did not initialize its owned PID/monitor')
            time.sleep(.01)
        return guest

    def test_qmp_quit_preserves_evidence(self):
        guest = self.start_guest()
        evidence = self.directory / 'serial.log'
        evidence.write_text('failure scene\n')
        cleanup.close_guest(self.pidfile, self.qmp)
        self.assertEqual(guest.wait(timeout=3), 0)
        self.assertEqual(evidence.read_text(), 'failure scene\n')

    def test_missing_monitor_terminates_owned_guest(self):
        guest = self.start_guest(monitor=False)
        cleanup.close_guest(self.pidfile, self.qmp)
        self.assertEqual(guest.wait(timeout=3), 0)

    def test_stale_pidfile_never_signals_caller(self):
        self.pidfile.write_text(str(os.getpid()))
        with self.assertRaisesRegex(RuntimeError, 'different process'):
            cleanup.close_guest(self.pidfile, self.qmp)
        os.kill(os.getpid(), 0)

    def test_missing_pidfile_is_already_clean(self):
        cleanup.close_guest(self.pidfile, self.qmp)

    def test_a_different_pidfile_cannot_claim_a_real_qemu(self):
        guest = self.start_guest()
        different = self.directory / 'different.pid'
        different.write_text(str(guest.pid))
        with self.assertRaisesRegex(RuntimeError, 'different process'):
            cleanup.close_guest(different, self.qmp)
        self.assertIsNone(guest.poll())

    def test_controller_must_be_a_child_of_the_runner(self):
        with self.assertRaisesRegex(RuntimeError, 'unowned test controller'):
            cleanup.close_child(os.getpid(), os.getpid())
        os.kill(os.getpid(), 0)

    def test_runner_term_cleans_daemon_and_keeps_exit_status(self):
        program = '''
source "$1/qemu-test-cleanup.sh"
qemu_test_register_guest "$2" "$3"
pidfile=$2
shift 3
"$@" -daemonize
echo "$(<"$pidfile")"
kill -TERM $$
'''
        result = subprocess.run(['bash', '-c', program, 'cleanup-test', str(TOOLS),
                                 str(self.pidfile), str(self.qmp), *self.command()],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
        self.assertEqual(result.returncode, 143, result.stderr.decode())
        self.assertIsNone(cleanup.process_info(int(result.stdout)))

    def test_runner_failure_reaps_its_controller(self):
        program = '''
source "$1/qemu-test-cleanup.sh"
python3 -c 'import time; time.sleep(60)' cleanup-child-fixture >/dev/null 2>&1 &
controller=$!
qemu_test_register_child "$controller"
echo "$controller"
exit 7
'''
        result = subprocess.run(['bash', '-c', program, 'cleanup-test', str(TOOLS)],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
        self.controllers.append(int(result.stdout))
        self.assertEqual(result.returncode, 7, result.stderr.decode())
        self.assertIsNone(cleanup.process_info(int(result.stdout)))


if __name__ == '__main__':
    unittest.main()
