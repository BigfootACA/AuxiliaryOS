# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise cancellation with bounded real descendants, without a VM."""
import ctypes
import os
import signal
import shutil
import subprocess
import sys
import time
import unittest
from unittest.mock import patch

import owned_process


PR_SET_CHILD_SUBREAPER = 36
PR_GET_CHILD_SUBREAPER = 37


class StopTest(unittest.TestCase):
    def test_none_has_no_process_group(self):
        with patch.object(owned_process.os, 'killpg') as kill:
            owned_process.stop(None)
        kill.assert_not_called()

    def test_force_kill_follows_the_interrupt_grace_period(self):
        class Child:
            pid = 12345

            def __init__(self):
                self.timeouts = []

            def wait(self, timeout):
                self.timeouts.append(timeout)
                if len(self.timeouts) == 1:
                    raise subprocess.TimeoutExpired('diagnostic', timeout)

        child = Child()
        with patch.object(owned_process.os, 'killpg') as kill:
            owned_process.stop(child, interrupt=True)
        self.assertEqual(child.timeouts, [15, 3])
        self.assertEqual(kill.call_args_list, [
            unittest.mock.call(child.pid, signal.SIGINT),
            unittest.mock.call(child.pid, signal.SIGKILL),
        ])

    def test_vanished_group_still_reaps_the_direct_child(self):
        child = unittest.mock.Mock(pid=12345)
        with patch.object(owned_process.os, 'killpg', side_effect=ProcessLookupError):
            owned_process.stop(child)
        self.assertEqual(child.wait.call_count, 2)


@unittest.skipUnless(sys.platform.startswith('linux'), 'process ownership checks require Linux')
class DescendantTest(unittest.TestCase):
    def setUp(self):
        # Adopt only this test process's orphaned descendants, allowing every
        # helper to be waited for instead of leaving reaping to the host init.
        self.libc = ctypes.CDLL(None, use_errno=True)
        self.previous = ctypes.c_int()
        if self.libc.prctl(PR_GET_CHILD_SUBREAPER, ctypes.byref(self.previous), 0, 0, 0):
            self.skipTest('PR_GET_CHILD_SUBREAPER is unavailable')
        if self.libc.prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0):
            self.skipTest('PR_SET_CHILD_SUBREAPER is unavailable')
        self.addCleanup(self.libc.prctl, PR_SET_CHILD_SUBREAPER, self.previous.value, 0, 0, 0)

    def reap_worker(self, worker):
        try:
            os.kill(worker, signal.SIGKILL)
        except ProcessLookupError:
            pass
        try:
            os.waitpid(worker, 0)
        except ChildProcessError:
            pass

    def cleanup_tree(self, child, worker):
        owned_process.stop(child)
        self.reap_worker(worker)

    def start_tree(self, leader_exits=False, ignores_term=False):
        worker_code = (
            'import os,signal,time; '
            + ('signal.signal(signal.SIGTERM,signal.SIG_IGN); ' if ignores_term else '')
            + 'print(os.getpid(),flush=True); time.sleep(10)'
        )
        parent_code = (
            'import subprocess,sys,time; '
            'p=subprocess.Popen([sys.executable,"-c",sys.argv[1]],stdout=subprocess.PIPE,text=True); '
            'print(p.stdout.readline().strip(),flush=True); '
            + ('sys.exit(0)' if leader_exits else 'time.sleep(10)')
        )
        child = owned_process.start(
            [sys.executable, '-c', parent_code, worker_code],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        self.addCleanup(child.stderr.close)
        self.addCleanup(child.stdout.close)
        self.addCleanup(owned_process.stop, child)
        # The helper announces the descendant only after its signal policy
        # is installed. Its ten-second lifetime also bounds unexpected exits.
        worker = int(child.stdout.readline())
        self.addCleanup(self.cleanup_tree, child, worker)
        return child, worker

    def assert_worker_stopped(self, worker):
        limit = time.monotonic() + 3
        while time.monotonic() < limit:
            waited, _ = os.waitpid(worker, os.WNOHANG)
            if waited == worker:
                return
            time.sleep(.01)
        self.fail('owned diagnostic descendant survived cancellation')

    def test_cancellation_stops_the_child_and_descendant_but_not_caller(self):
        caller_group = os.getpgrp()
        child, worker = self.start_tree()
        self.assertEqual(os.getpgid(child.pid), child.pid)
        self.assertEqual(os.getpgid(worker), child.pid)
        self.assertNotEqual(child.pid, caller_group)
        owned_process.stop(child)
        self.assertEqual(child.returncode, -signal.SIGTERM)
        self.assert_worker_stopped(worker)
        self.assertEqual(os.getpgrp(), caller_group)

    def test_successful_leader_exit_does_not_leave_its_worker_running(self):
        child, worker = self.start_tree(leader_exits=True)
        self.assertEqual(child.wait(timeout=3), 0)
        owned_process.stop(child)
        self.assert_worker_stopped(worker)
        self.assertEqual(child.returncode, 0)

    def test_worker_ignoring_term_is_killed_even_if_the_leader_has_exited(self):
        child, worker = self.start_tree(leader_exits=True, ignores_term=True)
        self.assertEqual(child.wait(timeout=3), 0)
        owned_process.stop(child)
        self.assert_worker_stopped(worker)

    @unittest.skipUnless(shutil.which('timeout'), 'GNU timeout required')
    def test_hard_lifetime_stops_a_guest_ignoring_graceful_signals(self):
        caller_group = os.getpgrp()
        code = ('import os,signal,time; signal.signal(signal.SIGTERM,signal.SIG_IGN); '
                'print(os.getpid(),flush=True); time.sleep(10)')
        child = owned_process.start(
            ['timeout', '--signal=KILL', '1', sys.executable, '-c', code],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        self.addCleanup(child.stderr.close)
        self.addCleanup(child.stdout.close)
        self.addCleanup(owned_process.stop, child)
        worker = int(child.stdout.readline())
        self.addCleanup(self.cleanup_tree, child, worker)
        self.assertEqual(os.getpgid(worker), child.pid)
        self.assertEqual(child.wait(timeout=3), -signal.SIGKILL)
        self.assert_worker_stopped(worker)
        self.assertEqual(os.getpgrp(), caller_group)


if __name__ == '__main__':
    unittest.main()
