# SPDX-License-Identifier: LGPL-3.0-or-later
"""Observe physical EBS or capture native Windows without changing guest state."""
import json
import os
from pathlib import Path
import subprocess

import gdb


directory = Path(os.environ['EFI_WINDOWS_DIRECTORY'])
expected_level = int(os.environ['EFI_WINDOWS_LEVEL'])
symbols = {}
for line in subprocess.check_output(['nm', '--defined-only', gdb.current_progspace().filename], text=True).splitlines():
    fields = line.split()
    if len(fields) == 3:
        symbols[fields[2]] = int(fields[0], 16)


def address(name):
    if name in symbols:
        return symbols[name]
    matches = [value for key, value in symbols.items() if key.startswith(name + '.lto_priv.')]
    if len(matches) != 1:
        raise gdb.GdbError('missing or ambiguous symbol ' + name)
    return matches[0]


def word(name):
    return int(gdb.parse_and_eval('$' + name)) & ((1 << 64) - 1)


def save(name, data):
    destination = directory / name
    if destination.exists():
        raise RuntimeError('refusing to overwrite ' + str(destination))
    pending = directory / (name + '.pending')
    with pending.open('x') as stream:
        json.dump(data, stream, indent=2)
        stream.write('\n')
    pending.rename(destination)


def traces():
    for storage, counter, capacity in (('trace_records', 'trace_sequence', 1024), ('handoff_trace_records', 'handoff_trace_sequence', 128)):
        count = int(gdb.Value(address(counter)).cast(gdb.lookup_type('uint64_t').pointer()).dereference())
        records = gdb.Value(address(storage)).cast(gdb.lookup_type('efi_service_trace_record').pointer())
        rows = []
        for index in range(max(0, count - capacity), count):
            record = records[index % capacity]
            row = {key: int(record[key]) for key in (
                'sequence', 'call', 'domain', 'task', 'image', 'pc', 'lr', 'handoff_status',
                'handoff_error', 'memory_map_key', 'inventory_version', 'blocking_task',
            )}
            row.update({key: str(record[key]) for key in ('service', 'phase', 'handoff_stage', 'blocking_reason')})
            first, last = record['arguments'].type.range()
            row['arguments'] = [int(record['arguments'][index]) for index in range(first, last + 1)]
            rows.append(row)
        save(storage + '.json', {'count': count, 'records': rows})


def capture(label, image=None):
    data = {'label': label, 'cpus': []}
    selected = gdb.selected_thread()
    for thread in gdb.selected_inferior().threads():
        thread.switch()
        cpu = {'thread': thread.num, 'registers': {}}
        for name in (
            'pc', 'sp', 'cpsr', 'ELR_EL1', 'ESR_EL1', 'FAR_EL1', 'VBAR_EL1', 'SCTLR_EL1', 'TCR_EL1', 'TTBR0_EL1', 'TTBR1_EL1',
            'ELR_EL2', 'ESR_EL2', 'FAR_EL2', 'HCR_EL2', 'ID_AA64ISAR0_EL1', 'ID_AA64ISAR1_EL1',
        ):
            try:
                cpu['registers'][name] = hex(word(name))
            except (gdb.error, TypeError, ValueError):
                pass
        for name in ('pc', 'ELR_EL1', 'ELR_EL2'):
            try:
                cpu[name + '_instruction'] = bytes(gdb.selected_inferior().read_memory(word(name), 4)).hex()
            except (gdb.error, TypeError, ValueError):
                pass
        data['cpus'].append(cpu)
    selected.switch()
    if image is not None:
        data['domain'] = int(image['domain']['id'])
        data['logical_cpu'] = str(image['arm64_cpu'])
        if int(image['el1']):
            data['native_cpu'] = str(image['el1']['state'])
    save(label + '.json', data)
    (directory / (label + '-registers.txt')).write_text(gdb.execute('thread apply all info all-registers', to_string=True))
    (directory / (label + '-stacks.txt')).write_text(gdb.execute('thread apply all bt 20', to_string=True))
    if not (directory / 'trace_records.json').exists() and label != 'native':
        traces()


class Continuation(gdb.Breakpoint):
    def __init__(self, pc):
        self.pc = pc
        super().__init__(f'*{pc:#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)

    def stop(self):
        self.enabled = False
        if word('pc') != self.pc or word('cpsr') & 15 != (9 if expected_level == 2 else 5):
            capture('wrong-level')
        else:
            save('handoff.json', {'level': expected_level, 'pc': hex(word('pc')), 'pstate': hex(word('cpsr'))})
            gdb.write(f'PHY_HANDOFF_LEVEL_PASS: EL{expected_level} PC={self.pc:#x}\n')
        return True


class Preparation(gdb.Breakpoint):
    def stop(self):
        self.enabled = False
        handoff = gdb.parse_and_eval('(kexec_arm64_handoff*)$x0').dereference()
        target = handoff['plan']['target']
        if int(target['level']) != expected_level:
            capture('wrong-plan')
            return True
        traces()
        save('pending-mmu.json', {
            'level': int(target['level']), 'pc': hex(int(target['pc'])), 'sp': hex(int(target['sp'])),
            'mmu': {field.name: int(handoff['mmu'][field.name]) for field in handoff['mmu'].type.fields()},
            'el2': {field.name: int(handoff['el2'][field.name]) for field in handoff['el2'].type.fields()},
        })
        self.continuation = Continuation(int(target['pc']))
        return False


class Abort(gdb.Breakpoint):
    def stop(self):
        image = gdb.parse_and_eval('(efi_execution*)$x0').dereference()
        reason = gdb.parse_and_eval('(char*)$x2').string(length=256).split('\0', 1)[0]
        gdb.write('EFI_ABORT_REASON: ' + reason + '\n')
        capture('efi-abort', image)
        return True


class Panic(gdb.Breakpoint):
    def stop(self):
        capture('kernel-panic')
        return True


if os.environ.get('EFI_WINDOWS_CAPTURE_ONLY') == '1':
    capture('native')
else:
    preparation = Preparation('*kexec_arm64_enter', internal=True)
    abort = Abort('*efi_execution_abort', internal=True)
    panic = Panic(f'*{address("panic"):#x}', internal=True)
    gdb.execute('continue')
    if not any((directory / name).exists() for name in ('handoff.json', 'efi-abort.json', 'kernel-panic.json', 'wrong-level.json', 'wrong-plan.json')):
        capture('interrupted')
