#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Capture stalled x86 test CPUs without changing guest execution state."""
import json
import socket
import sys

with socket.socket(socket.AF_UNIX) as sock:
    sock.connect(sys.argv[1])
    stream = sock.makefile("rwb", buffering=0)
    print(stream.readline().decode().strip())

    def command(name, arguments=None):
        request = {"execute": name}
        if arguments is not None:
            request["arguments"] = arguments
        stream.write(json.dumps(request).encode() + b"\n")
        while True:
            reply = json.loads(stream.readline())
            if "return" in reply or "error" in reply:
                return reply

    command("qmp_capabilities")
    print(command("query-cpus-fast"))
    for line in ["info registers -a", "info cpus"]:
        print(line, command("human-monitor-command", {"command-line": line}))
    for cpu in command("query-cpus-fast")["return"]:
        index = cpu["cpu-index"]
        print("lapic", index, command("human-monitor-command", {
            "command-line": "info lapic", "cpu-index": index,
        }))
