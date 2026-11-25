# SPDX-License-Identifier: LGPL-3.0-or-later
"""Read the NT process list while an owned QEMU CPU is running the guest."""

from functools import lru_cache
import json
import os
from pathlib import Path
import sys

import gdb

directory = Path(__file__).resolve().parent if '__file__' in globals() else Path('utils/efi-windows').resolve()
sys.path.insert(0, str(directory))
from native_memory import NativeMemoryError, PhysicalRamReader, stage1_read
from native_state import NativeStateError, collect_native_bugcheck, collect_native_state


def reg(name):
    return int(gdb.parse_and_eval('$' + name)) & ((1 << 64) - 1)


def capture():
    bounds = json.loads(os.environ['EFI_VM_RAM_BOUNDS'])
    physical = lru_cache(maxsize=4096)(PhysicalRamReader(gdb.execute, [bounds]))
    for cpu in gdb.selected_inferior().threads():
        cpu.switch()
        try:
            # HCR.VM marks the active Stage-2 context; only EL0 or EL1 is guest.
            if not (reg('HCR_EL2') & 1) or (reg('cpsr') & 15) not in (0, 4, 5):
                continue
            ttbr0, ttbr1, tcr = (reg(name) for name in ('TTBR0_EL1', 'TTBR1_EL1', 'TCR_EL1'))

            def read(address, size):
                try:
                    return stage1_read(physical, ttbr0, ttbr1, tcr, address, size)
                except NativeMemoryError as error:
                    raise OSError(str(error)) from error

            vbar = reg('VBAR_EL1')
            try:
                state = collect_native_state(read, vbar)
            except (NativeMemoryError, NativeStateError, OSError):
                # A bugcheck can precede initialization of the process list.
                state = collect_native_bugcheck(read, vbar)
                if not any(int(value, 16) for value in state['bugcheck']):
                    raise
                state['processes'] = []
            gdb.write('EFI-VM-NT ' + json.dumps(state) + '\n')
            return
        except (gdb.error, NativeMemoryError, NativeStateError, OSError, ValueError) as error:
            gdb.write(f'CPU {cpu.num}: {error}\n')


try:
    capture()
finally:
    gdb.execute('detach', to_string=True)
