# SPDX-License-Identifier: LGPL-3.0-or-later
"""Read optional allocation-free handoff checkpoints using the matching ELF."""

from pathlib import Path
import re
import subprocess


def _trace_symbols(kernel_elf):
    symbols = subprocess.run(["nm", str(kernel_elf)], capture_output=True, text=True, timeout=10, check=True)
    addresses = {}
    for line in symbols.stdout.splitlines():
        fields = line.split()
        if len(fields) != 3:
            continue
        name = fields[2].split(".")[0]
        if name in ("trace_sequence", "trace_records"):
            addresses[name] = int(fields[0], 16)
    return addresses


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
                if name in ("trace_sequence", "trace_records", "handoff_trace_sequence", "handoff_trace_records"):
                    addresses[name] = int(fields[0], 16)
            if "handoff_trace_sequence" in addresses and "handoff_trace_records" in addresses:
                counter, storage, capacity = "handoff_trace_sequence", "handoff_trace_records", 128
            else:
                counter, storage, capacity = "trace_sequence", "trace_records", 1024
            if counter not in addresses or storage not in addresses:
                capture.write("Matching ELF does not contain the optional trace storage\n")
                return
            subprocess.run(
                [
                    "gdb", "-nx", "-q", "-batch", str(kernel_elf),
                    "-ex", "target remote " + str(directory / "gdb.sock"),
                    "-ex", f"set $efi_trace_sequence_address = {addresses[counter]:#x}",
                    "-ex", f"set $efi_trace_storage_address = {addresses[storage]:#x}",
                    "-ex", f"set $efi_trace_capacity = {capacity}",
                    "-x", str(Path(__file__).with_name("dump-handoff.gdb")),
                ],
                stdout=capture, stderr=subprocess.STDOUT, timeout=15, check=False,
            )
        except subprocess.TimeoutExpired:
            capture.write("Handoff trace capture timed out\n")
        except subprocess.CalledProcessError as error:
            capture.write(f"Matching ELF symbol lookup failed: {error}\n")


def check_runtime_properties(directory, kernel_elf=None):
    """Prove Linux consumed EFI_RT_PROPERTIES_TABLE from the handoff.

    Linux prints RTPROP=<physical address> in its EFI banner only when the
    configuration table carries EFI_RT_PROPERTIES_TABLE_GUID. AuxiliaryOS
    never prints that token, so it also proves the new kernel walked the
    handed-off table before it chose which runtime calls are safe.
    """
    directory = Path(directory)
    log = directory / "serial.log"
    text = log.read_text(errors="replace")
    match = re.search(r"\befi: .*RTPROP=(0x[0-9a-fA-F]+)", text)
    if not match:
        raise RuntimeError("Linux did not consume EFI_RT_PROPERTIES_TABLE:\n" +
                           "missing RTPROP= address in the Linux EFI banner")
    return f"Linux consumed EFI_RT_PROPERTIES_TABLE at {match.group(1)} (RTPROP)"
