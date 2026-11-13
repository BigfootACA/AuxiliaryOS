#!/usr/bin/env python3
"""Unit checks for request-time host clock validation."""

import http.client
import importlib.util
from pathlib import Path
import tempfile
import threading
import unittest
from unittest.mock import Mock, patch

from network_clock import clock_skew_within_limit, validate_clock_report


SERVER_PATH = Path(__file__).with_name("network-http-server.py")
SERVER_SPEC = importlib.util.spec_from_file_location("network_http_server", SERVER_PATH)
assert SERVER_SPEC and SERVER_SPEC.loader
SERVER = importlib.util.module_from_spec(SERVER_SPEC)
SERVER_SPEC.loader.exec_module(SERVER)


class NetworkClockTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.records_path = Path(self.temp.name) / "clock-records.txt"
        SERVER.RegressionHandler.host_epoch_records = str(self.records_path)
        self.httpd = SERVER.RegressionServer(("127.0.0.1", 0), SERVER.RegressionHandler)
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.thread.start()

    def tearDown(self) -> None:
        self.httpd.shutdown()
        self.httpd.server_close()
        self.thread.join()
        self.temp.cleanup()

    def host_epoch(self) -> str:
        connection = http.client.HTTPConnection(*self.httpd.server_address)
        connection.request("GET", "/host-epoch")
        response = connection.getresponse()
        body = response.read().decode("ascii")
        connection.close()
        self.assertEqual(response.status, 200)
        return body

    def test_each_request_samples_host_time(self) -> None:
        source = Mock(side_effect=(1000, 1061))
        request_clock = Mock(side_effect=(1001, 1062))
        with (
            patch.object(SERVER.RegressionHandler, "host_epoch_source", source),
            patch.object(
                SERVER.RegressionHandler, "host_request_epoch_source", request_clock
            ),
        ):
            self.assertEqual(self.host_epoch(), "1000\n")
            self.assertEqual(self.host_epoch(), "1061\n")
        self.assertEqual(source.call_count, 2)
        self.assertEqual(request_clock.call_count, 2)
        self.assertEqual(
            self.records_path.read_text(encoding="ascii"),
            "1001\n1062\n",
        )

    def test_frozen_response_clock_is_rejected_by_request_time(self) -> None:
        with (
            patch.object(
                SERVER.RegressionHandler,
                "host_epoch_source",
                staticmethod(lambda: 1000),
            ),
            patch.object(SERVER.time, "time", return_value=1061),
        ):
            response_epoch = self.host_epoch()
        self.assertEqual(response_epoch, "1000\n")
        self.assertEqual(self.records_path.read_text(encoding="ascii"), "1061\n")
        self.assertTrue(clock_skew_within_limit(410, int(response_epoch)))
        with self.assertRaisesRegex(ValueError, "outside the ten-minute host window"):
            validate_clock_report(410, str(self.records_path))

    def test_delayed_clock_check_uses_request_sample(self) -> None:
        server_started = 1000
        host_at_request = 1061
        guest_behind = 410
        self.assertTrue(clock_skew_within_limit(guest_behind, server_started))
        self.assertFalse(clock_skew_within_limit(guest_behind, host_at_request))
        self.records_path.write_text("1000\n1061\n", encoding="ascii")
        with self.assertRaisesRegex(ValueError, "expected one host request sample"):
            validate_clock_report(
                guest_behind, str(self.records_path)
            )
        self.records_path.write_text("1061\n", encoding="ascii")
        with self.assertRaisesRegex(ValueError, "outside the ten-minute host window"):
            validate_clock_report(
                guest_behind, str(self.records_path)
            )
        guest_ahead_within_limit = host_at_request + 550
        self.assertEqual(
            validate_clock_report(
                guest_ahead_within_limit,
                str(self.records_path),
            ),
            550,
        )

    def test_stale_host_sample_inside_qemu_window_fails(self) -> None:
        qemu_start = 1000
        qemu_end = 2000
        stale_host_epoch = qemu_start
        self.assertTrue(qemu_start <= stale_host_epoch <= qemu_end)
        self.assertTrue(clock_skew_within_limit(1000, stale_host_epoch))
        request_sample = qemu_end
        self.records_path.write_text(f"{request_sample}\n", encoding="ascii")
        with self.assertRaisesRegex(ValueError, "outside the ten-minute host window"):
            validate_clock_report(1000, str(self.records_path))

    def test_missing_or_malformed_host_sample_fails(self) -> None:
        for record, message in (
            ("", "expected one host request sample"),
            ("not-an-epoch\n", "malformed host request sample"),
        ):
            with self.subTest(record=record):
                self.records_path.write_text(record, encoding="ascii")
                with self.assertRaisesRegex(ValueError, message):
                    validate_clock_report(1000, str(self.records_path))


if __name__ == "__main__":
    unittest.main()
