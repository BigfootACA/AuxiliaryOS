# SPDX-License-Identifier: LGPL-3.0-or-later
"""Identify executed shell checks independently of TTY echo and log newlines."""

import re
import secrets


class ShellProof:
    def __init__(self):
        self.token = secrets.token_hex(16)

    @staticmethod
    def validate(marker):
        if not re.fullmatch(r"[A-Za-z0-9-]+", marker):
            raise ValueError("shell proof markers must be nonempty ASCII words")

    def command(self, marker):
        self.validate(marker)
        # The complete frame cannot occur in the command or its TTY echo.
        return f"printf '\\n%s:%s:%s\\n' {self.token} {marker} {self.token}"

    def check(self, marker, condition=None):
        command = self.command(marker)
        if condition:
            command = f"if {condition}; then {command}; else {self.command(marker + '-FAIL')}; fi"
        # BusyBox line editing has a bounded input buffer; never send a script
        # containing every check as one growing interactive command.
        if len(command.encode("ascii")) >= 1024 or "\n" in command or "\r" in command:
            raise ValueError("shell checks must fit a single bounded input line")
        return command + "\n"

    def contains(self, output, marker):
        self.validate(marker)
        frame = f"{self.token}:{marker}:{self.token}".encode("ascii")
        return frame in output
