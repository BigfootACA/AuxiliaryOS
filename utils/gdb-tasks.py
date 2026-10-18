# SPDX-License-Identifier: LGPL-3.0-or-later
"""Bounded read-only snapshots of stopped kernel tasks and saved ARM64 stacks."""
import gdb


def text(address, limit):
    if not int(address):
        return ''
    raw = gdb.selected_inferior().read_memory(int(address), limit).tobytes()
    return raw.split(b'\0', 1)[0].decode(errors='replace')


def saved_stack(owner):
    if int(owner['oncpu']):
        gdb.write('  SAVED skipped: task owns a CPU; use its live registers/backtrace\n')
        return
    context = owner['ctx']
    if int(context['arch']) != int(gdb.parse_and_eval('ARCH_ARM64')):
        gdb.write('  SAVED skipped: no saved ARM64 context\n')
        return
    frame = context['arm64']
    low, size = int(owner['stack']), int(owner['stack_len'])
    high = low+size
    stack, pointer, pc = int(frame['sp']), int(frame['fp']), int(frame['elr'])
    gdb.write(f'  SAVED pc={pc:#x} sp={stack:#x} fp={pointer:#x} stack=[{low:#x},{high:#x})\n')
    if not low or size < 16 or high > 1 << 64 or not low <= stack < high:
        gdb.write('  SAVED skipped: saved SP is not within the owned kernel stack\n')
        return
    seen = set()
    for depth in range(16):
        symbol = gdb.execute(f'info symbol {pc:#x}', to_string=True).strip()
        gdb.write(f'  #{depth} {pc:#x} {symbol}\n')
        if pointer in seen or pointer & 15 or not low <= pointer <= high-16:
            break
        seen.add(pointer)
        pair = gdb.selected_inferior().read_memory(pointer, 16).tobytes()
        pointer, link = (int.from_bytes(pair[index:index+8], 'little') for index in (0, 8))
        if not link:
            break
        pc = link-4


class KernelTasks(gdb.Command):
    def __init__(self):
        super().__init__('kernel-tasks', gdb.COMMAND_STATUS)

    def invoke(self, argument, from_tty):
        del from_tty
        if argument.strip():
            raise gdb.GdbError('Usage: kernel-tasks')
        for name in ('sched_ready_count', 'sched_timed_count', 'sched_next_wake',
                     'sched_zombie_count', 'sched_handoff_active', 'free_pages_count', 'total_pages_count'):
            try:
                gdb.write(f'{name}={gdb.parse_and_eval(name)}\n')
            except gdb.error as error:
                gdb.write(f'{name}: {error}\n')
        task_type = gdb.lookup_type('task')
        offsets = {field.name: int(field.bitpos)//8 for field in task_type.fields() if field.name}
        node = gdb.parse_and_eval('sched_tasks')
        seen = set()
        count = 0
        while int(node) and int(node) not in seen and count < 1024:
            address = int(node)-offsets['all']
            seen.add(int(node))
            raw = gdb.selected_inferior().read_memory(address, task_type.sizeof).tobytes()
            owner = gdb.Value(raw, task_type)
            try:
                name = text(owner['name'], 64)
                command = ''
                length = min(int(owner['cmdline_len']), 256)
                if length and int(owner['cmdline']):
                    command = gdb.selected_inferior().read_memory(int(owner['cmdline']), length).tobytes()
                    command = command.rstrip(b'\0').replace(b'\0', b' ').decode(errors='replace')
                waiting = owner['waiting']
                wait = text(waiting['name'], 64) if int(waiting) else ''
                gdb.write(
                    f'TASK pid={owner["pid"]} ppid={owner["ppid"]} name={name!r} '
                    f'state={owner["state"]} queue={owner["queue_kind"]} on_cpu={owner["oncpu"]} '
                    f'wait={wait!r} wake_at={owner["wake_at"]} timed={owner["timed_queued"]} '
                    f'switches={owner["switches"]} runtime_ms={owner["runtime_ms"]} '
                    f'waitable={owner["handoff_waitable"]} frozen={owner["handoff_frozen"]}\n'
                )
                if command:
                    gdb.write(f'  ARGV {command!r}\n')
                if not bool(owner['is_idle']):
                    saved_stack(owner)
            except (gdb.error, TypeError, ValueError) as error:
                gdb.write(f'  TASK {address:#x} snapshot error: {error}\n')
            node = owner['all']['next']
            count += 1
        gdb.write(f'TASK_SNAPSHOT count={count} truncated={bool(int(node))}\n')


KernelTasks()
