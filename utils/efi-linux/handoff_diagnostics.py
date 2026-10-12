# SPDX-License-Identifier: LGPL-3.0-or-later
"""Read optional allocation-free handoff checkpoints using the matching ELF."""

from pathlib import Path
import subprocess


def capture_handoff(directory, kernel_elf=None):
    directory = Path(directory)
    kernel_elf = Path(kernel_elf) if kernel_elf else directory / "kernel.elf"
    with (directory / "handoff-state.log").open("w") as capture:
        try:
            symbols = subprocess.run(["nm", str(kernel_elf)], capture_output=True, text=True, timeout=10, check=True)
            addresses = {}
            for line in symbols.stdout.splitlines():
                fields = line.split()
                if len(fields) != 3:
                    continue
                name = fields[2].split(".")[0]
                if name in ("trace_sequence", "trace_records"):
                    addresses[name] = int(fields[0], 16)
            if len(addresses) != 2:
                capture.write("Matching ELF does not contain the optional trace storage\n")
                return
            subprocess.run(
                [
                    "gdb", "-nx", "-q", "-batch", str(kernel_elf),
                    "-ex", "target remote " + str(directory / "gdb.sock"),
                    "-ex", f"set $efi_trace_sequence_address = {addresses['trace_sequence']:#x}",
                    "-ex", f"set $efi_trace_storage_address = {addresses['trace_records']:#x}",
                    "-x", str(Path(__file__).with_name("dump-handoff.gdb")),
                ],
                stdout=capture, stderr=subprocess.STDOUT, timeout=15, check=False,
            )
        except subprocess.TimeoutExpired:
            capture.write("Handoff trace capture timed out\n")
        except subprocess.CalledProcessError as error:
            capture.write(f"Matching ELF symbol lookup failed: {error}\n")
