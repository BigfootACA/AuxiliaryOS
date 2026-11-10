#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Unit tests for ADB load-test process, frame and counter handling."""

import base64
import importlib.util
import json
import os
from pathlib import Path
import shlex
import signal
import subprocess
import tempfile
import time
import unittest


HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location(
    "adb_under_load", HERE / "test-adb-under-load.py")
load = importlib.util.module_from_spec(spec)
spec.loader.exec_module(load)


def perf_frame(payload, wc_status=0, base64_status=0, size=None, trailing=""):
    if size is None:
        size = len(payload)
    encoded = base64.b64encode(payload).decode()
    return (
        "printf '\\n__ADB_UNDER_LOAD_PERF_BEGIN__\\n'\n"
        f"{load.PERF_FRAME_BEGIN}\n"
        f"{encoded}\n"
        f"{load.PERF_FRAME_END} {wc_status} {base64_status} {size}\n"
        "__CONFD_7__:0\n"
        f"{trailing}"
    )


class PerfFrameTest(unittest.TestCase):
    def test_frame_excludes_command_echo_and_console_tail(self):
        payload = b"PERFILE\x00with binary data"
        text = perf_frame(payload, trailing="kernel log after the frame\n")
        self.assertEqual(load.decode_perf_frame(text), payload)

    def test_base64_failure_is_not_reported_as_empty_samples(self):
        with self.assertRaisesRegex(AssertionError, "base64 failed"):
            load.decode_perf_frame(perf_frame(b"x", base64_status=1))

    def test_wc_failure_is_rejected(self):
        with self.assertRaisesRegex(AssertionError, "wc -c failed"):
            load.decode_perf_frame(perf_frame(b"x", wc_status=1))

    def test_declared_size_must_match_decoded_bytes(self):
        with self.assertRaisesRegex(AssertionError, "size mismatch"):
            load.decode_perf_frame(perf_frame(b"abc", size=4))

    def test_empty_sample_is_rejected(self):
        with self.assertRaisesRegex(AssertionError, "empty"):
            load.decode_perf_frame(perf_frame(b""))

    def test_requires_explicit_end_frame(self):
        text = perf_frame(b"sample").split(load.PERF_FRAME_END)[0]
        with self.assertRaisesRegex(AssertionError, "end frame"):
            load.decode_perf_frame(text)


class RecordingGuest:
    def __init__(self, responses):
        self.responses = responses
        self.commands = []

    def command(self, command, timeout=30):
        self.commands.append(command)
        for needle, response in self.responses:
            if needle not in command:
                continue
            if isinstance(response, Exception):
                raise response
            return response
        raise AssertionError(f"unexpected command: {command}")


class LocalGuest:
    def wait_diagnostics(self):
        return {"transport": "local process fixture"}

    def __init__(self):
        self.commands = []

    def command(self, command, timeout=30):
        self.commands.append(command)
        if "pkill" in command or "killall" in command:
            raise AssertionError("pattern process kill is forbidden")
        result = subprocess.run(
            ["bash", "-c", command], text=True, capture_output=True,
            timeout=timeout)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)
        return result.stdout


class PerfProcessTest(unittest.TestCase):
    def test_start_records_the_perf_child_not_the_tracee(self):
        guest = RecordingGuest([
            ("rm -f /tmp/perf.data", ""),
            ("perf record", ""),
            ("cat /tmp/perf.pid", "4242\n"),
            ("kill -0 4242", ""),
        ])
        self.assertEqual(load.start_perf(guest, 91), 4242)
        self.assertTrue(any("echo $! > /tmp/perf.pid" in command
                            for command in guest.commands))
        self.assertFalse(any("pidof" in command for command in guest.commands))

    def test_exact_pid_kill_leaves_an_identical_neighbour_alive(self):
        command = "exec -a 'perf record -p 1 adb-tcp-tx' sleep 30"
        first = subprocess.Popen(["bash", "-c", command])
        second = subprocess.Popen(["bash", "-c", command])
        try:
            time.sleep(0.1)
            os.kill(first.pid, 0)
            os.kill(second.pid, 0)
            guest = LocalGuest()
            load.stop_perf(guest, first.pid)
            self.assertEqual(first.wait(timeout=5), -signal.SIGINT)
            os.kill(second.pid, 0)
            self.assertTrue(all("pkill" not in command and "killall" not in command
                                for command in guest.commands))
        finally:
            if first.poll() is None:
                first.terminate()
                first.wait(timeout=5)
            if second.poll() is None:
                second.terminate()
                second.wait(timeout=5)


class CounterTest(unittest.TestCase):
    def responses(self, adb_value=None, dwc3_value=None,
                  dwc3_error=None):
        adb_path = load.ADB_COUNTER_PATH
        dwc_path = f"{load.DWC3_COUNTER_ROOT}/usb-counter"
        adb_listing = json.dumps([
            {"path": adb_path, "name": "Counters"}])
        dwc_listing = json.dumps([
            {"path": dwc_path, "name": "Counters",
             "error": 5 if dwc3_error else 0}])
        adb = adb_value if adb_value is not None else {"out_completions": 3}
        dwc = dwc3_value if dwc3_value is not None else {"irq_count": 9}
        return [
            (f"busctl --json list {adb_path}", adb_listing + "\n"),
            (f"busctl --json get {adb_path} Counters",
             json.dumps({"version": 1, "pid": 0, "value": adb}) + "\n"),
            (f"busctl --json list {load.DWC3_COUNTER_ROOT}", dwc_listing + "\n"),
            (f"busctl --json get {dwc_path} Counters",
             json.dumps({"version": 1, "pid": 0, "value": dwc}) + "\n"),
        ]

    def test_all_discovered_counter_maps_are_recorded(self):
        counters = load.collect_counters(RecordingGuest(self.responses()), 4)
        self.assertEqual(counters["adb"], {"out_completions": 3})
        self.assertEqual(counters["dwc3-0-usb-counter"], {"irq_count": 9})

    def test_empty_adb_map_fails_the_test(self):
        with self.assertRaisesRegex(AssertionError, "empty"):
            load.collect_counters(RecordingGuest(self.responses(adb_value={})), 1)

    def test_empty_dwc3_map_fails_the_test(self):
        with self.assertRaisesRegex(AssertionError, "empty"):
            load.collect_counters(
                RecordingGuest(self.responses(dwc3_value={})), 1)

    def test_unavailable_dwc3_counter_fails_the_test(self):
        with self.assertRaisesRegex(AssertionError, "unavailable"):
            load.collect_counters(
                RecordingGuest(self.responses(dwc3_error=True)), 1)

    def test_adb_read_error_fails_the_test(self):
        responses = self.responses()
        responses[1] = (responses[1][0], RuntimeError("read failed"))
        with self.assertRaises(RuntimeError):
            load.collect_counters(RecordingGuest(responses), 1)


class ExportFileTest(unittest.TestCase):
    def test_export_writes_only_the_framed_nonempty_sample(self):
        payload = b"perf file"
        guest = RecordingGuest([("base64 /tmp/perf.data",
                                 perf_frame(payload))])
        with tempfile.TemporaryDirectory() as directory:
            size = load.export_perf(guest, Path(directory), "adb-adbd-1")
            output = Path(directory) / "adb-adbd-1.perf.txt"
            self.assertEqual(size, len(payload))
            self.assertEqual(output.read_bytes(), payload)


if __name__ == "__main__":
    unittest.main()
