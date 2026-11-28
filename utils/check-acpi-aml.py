#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Validate the kernel's emitted AML with ACPICA's independent disassembler/compiler."""

import argparse
import os
import pathlib
import re
import select
import signal
import shutil
import subprocess
import sys
import time
import zlib

try:
    sys.path.insert(0, str(pathlib.Path(__file__).with_name("efi-windows")))
    from acpi_graph import Graph
except ImportError:
    Graph = None

ROOT = pathlib.Path(__file__).resolve().parents[1]
ACPICA_BIN = ROOT / "libs/acpica/upstream/generate/unix/bin"
MAX_LOG = 8 * 1024 * 1024
MAX_AML = 2 * 1024 * 1024
MAX_TOOL_OUTPUT = 2 * 1024 * 1024


def default_tool(name):
    host = shutil.which(name)
    return pathlib.Path(host) if host else ACPICA_BIN / name


def run_tool(command, log, timeout):
    """Run ACPICA with both a wall clock and captured-output bound."""
    process = subprocess.Popen(
        command,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        start_new_session=True,
    )
    captured = bytearray()
    failure = None
    deadline = time.monotonic() + timeout
    try:
        while True:
            if process.stdout is None:
                raise RuntimeError("ACPICA output pipe is unavailable")
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                failure = RuntimeError("ACPICA command timed out")
                break
            ready, _, _ = select.select([process.stdout], [], [], remaining)
            if not ready:
                failure = RuntimeError("ACPICA command timed out")
                break
            chunk = os.read(process.stdout.fileno(), 4096)
            if not chunk:
                break
            if len(captured) + len(chunk) > MAX_TOOL_OUTPUT:
                failure = RuntimeError("ACPICA output exceeds the size limit")
                break
            captured.extend(chunk)
        if failure is not None:
            os.killpg(process.pid, signal.SIGKILL)
        try:
            status = process.wait(timeout=1)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            status = process.wait(timeout=1)
    finally:
        if process.stdout is not None:
            process.stdout.close()
        log.write(captured)
    if failure is not None:
        raise failure
    if status:
        raise subprocess.CalledProcessError(status, command)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--iasl", type=pathlib.Path, default=default_tool("iasl"))
    parser.add_argument("--acpiexec", type=pathlib.Path, default=default_tool("acpiexec"))
    parser.add_argument("--timeout", type=float, default=30.0)
    parser.add_argument(
        "--graph",
        type=pathlib.Path,
        help="Optional acpi-kernel.json/acpi-efi.json directory to bind AML to the graph",
    )
    args = parser.parse_args()
    for tool in (args.iasl, args.acpiexec):
        if not tool.is_file():
            parser.error(
                f"{tool} is missing; install acpica-tools or pass --iasl/--acpiexec"
            )
    if args.timeout <= 0 or args.log.stat().st_size > MAX_LOG:
        parser.error("AML log is too large or timeout is not positive")
    lines = args.log.read_bytes().replace(b"\r", b"").splitlines()
    payload = bytearray()
    tables = []
    expected = None
    checksum = None
    for line in lines:
        if match := re.search(rb"AML export begin: (\d+)$", line):
            if expected is not None:
                raise RuntimeError("nested AML export")
            expected = int(match[1])
        elif match := re.search(rb"AML export data: ([0-9a-f]+)$", line):
            if expected is None or checksum is not None:
                raise RuntimeError("AML data outside an export")
            payload.extend(bytes.fromhex(match[1].decode()))
            if len(payload) > MAX_AML:
                raise RuntimeError("AML export exceeds the size limit")
        elif match := re.search(rb"AML export end: ([0-9a-f]{8})$", line):
            checksum = int(match[1], 16)
            if expected is None or len(payload) != expected or zlib.crc32(payload) != checksum:
                raise RuntimeError("invalid AML export size/CRC")
            tables.append(bytes(payload))
            payload.clear()
            expected = None
            checksum = None
    if expected is not None or not tables:
        raise RuntimeError("incomplete AML export")
    graph_tables = None
    if args.graph:
        if Graph is None:
            raise RuntimeError("ACPI graph checker is unavailable")
        graph_path = args.graph
        if graph_path.is_file():
            graph_dir, graph_name = graph_path.parent, graph_path.name
        else:
            graph_dir, graph_name = graph_path, "acpi-kernel.json"
        graph_tables = [node for node in Graph.from_manifest(graph_dir, graph_name).all_tables() if node.signature in ("DSDT", "SSDT")]
        if len(graph_tables) != len(tables):
            raise RuntimeError("AML export count does not match the ACPI graph")
        if any(expected.data != actual for expected, actual in zip(graph_tables, tables)):
            raise RuntimeError("AML export bytes do not match the ACPI graph")
    for index, table in enumerate(tables):
        if table[:4] not in (b"DSDT", b"SSDT") or sum(table) & 255:
            raise RuntimeError("invalid exported AML identity/checksum")
        if int.from_bytes(table[4:8], "little") != len(table):
            raise RuntimeError("invalid exported DSDT length")
        directory = args.output if len(tables) == 1 else args.output / f"table-{index}"
        directory.mkdir(parents=True, exist_ok=True)
        aml = directory / "kernel-dsdt.aml"
        aml.write_bytes(table)
        prefix = directory / "kernel-dsdt"
        with (directory / "iasl.log").open("wb") as log:
            run_tool([args.iasl, "-d", "-p", str(prefix), str(aml)], log, args.timeout)
            run_tool(
                [args.iasl, "-tc", "-p", str(directory / "roundtrip"), str(prefix.with_suffix(".dsl"))],
                log, args.timeout,
            )
            run_tool([args.acpiexec, "-b", "quit", str(directory / "roundtrip.aml")], log, args.timeout)
    print(f"PASS: ACPICA disassembled and recompiled {len(tables)} kernel DSDTs")


if __name__ == "__main__":
    main()
