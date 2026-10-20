# SPDX-License-Identifier: LGPL-3.0-or-later
"""Start isolated diagnostic jobs and stop their whole owned process group."""
import os
import signal
import subprocess


def start(arguments, **options):
    # Every job has its own session, so cancellation cannot signal the caller
    # or an unrelated VM. OCR and other descendants inherit this job's group.
    return subprocess.Popen(arguments, start_new_session=True, **options)


def stop(child, interrupt=False):
    if child is None:
        return

    def signal_group(number):
        try:
            os.killpg(child.pid, number)
        except ProcessLookupError:
            pass

    # Do not return merely because the direct child exited: a diagnostic
    # subprocess can still be running in the same session after losing it.
    signal_group(signal.SIGINT if interrupt else signal.SIGTERM)
    try:
        child.wait(timeout=15 if interrupt else 3)
    except subprocess.TimeoutExpired:
        pass
    finally:
        # Also stop descendants which ignored the graceful signal, including
        # those left behind when the group leader exited successfully.
        signal_group(signal.SIGKILL)
        child.wait(timeout=3)
