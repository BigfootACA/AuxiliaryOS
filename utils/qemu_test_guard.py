#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Supervise a guest independently of its behavioural assertions."""

import os
import threading
import time


def watch_guest(process, limit=None):
    limit = float(os.environ.get("QEMU_TEST_GUARD",
                                 os.environ.get("RUN_TESTS_FULL_LIMIT", "3600"))
                  if limit is None else limit)
    if limit <= 0:
        return process

    def supervise():
        deadline = time.monotonic() + limit
        while process.poll() is None:
            remaining = deadline - time.monotonic()
            if remaining > 0:
                time.sleep(min(remaining, 0.1))
                continue
            process.test_guard_expired = True
            try:
                process.terminate()
            except ProcessLookupError:
                return
            force = time.monotonic() + 5
            while process.poll() is None and time.monotonic() < force:
                time.sleep(0.05)
            if process.poll() is None:
                try:
                    process.kill()
                except ProcessLookupError:
                    pass
            return

    threading.Thread(target=supervise, daemon=True).start()
    return process


def guest_running(process):
    if getattr(process, "test_guard_expired", False):
        raise AssertionError("guest exceeded its external watchdog")
    return process.poll() is None
