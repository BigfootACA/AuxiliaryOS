# SPDX-License-Identifier: LGPL-3.0-or-later
"""Read bounded Windows diagnostics only after validating the mapped NT image."""
from dataclasses import dataclass
from enum import IntEnum
import struct
import uuid


class NativeStateError(RuntimeError):
    pass


class PeMachine(IntEnum):
    ARM64 = 0xaa64


class PeOptionalHeader(IntEnum):
    PE32_PLUS = 0x20b


class PeDebugType(IntEnum):
    CODEVIEW = 2


@dataclass(frozen=True)
class ProcessLayout:
    age: int
    active_head_rva: int
    links: int
    pid: int
    name: int
    bugcheck_rva: int
    pcr_prcb: int
    prcb_thread: int
    thread_process: int
    thread_teb: int
    idle_process_rva: int


# Matching ARM64 19041/19045 public NT symbols and original ARM64 accessors.
# PsGetProcessId/ImageFileName and PsGetNextProcess independently establish
# object-relative PID/name/list offsets; biased list bases can hide bad offsets.
# Never use these private offsets for an image with another CodeView identity.
LAYOUTS = {
    '7270b965-31b7-0be9-e87d-8aa1f9072813': ProcessLayout(
        age=1, active_head_rva=0xc16820, links=0x400, pid=0x3f8, name=0x560, bugcheck_rva=0xc2e520,
        pcr_prcb=0x980, prcb_thread=8, thread_process=0xb0, thread_teb=0xe8,
        idle_process_rva=0x1007478,
    ),
    # Original V4 ARM64 28000.1450 ntoskrnl RSDS age1; public symbol-server
    # PDB has the same GUID (its stripped container reports age6). Its type
    # records and original PsGetProcessId/ImageFileName/NextProcess accessors
    # independently agree on these EPROCESS offsets, unlike 19041's layout.
    '519f2d94-e56b-2d1b-0904-11bb997fe5af': ProcessLayout(
        age=1, active_head_rva=0xf7e1c0, links=0x1c8, pid=0x1c0, name=0x328, bugcheck_rva=0xf9a880,
        pcr_prcb=0x980, prcb_thread=8, thread_process=0xb0, thread_teb=0xe8,
        idle_process_rva=0x100dcc8,
    ),
}
KERNEL_SEARCH_BYTES = 16 * 1024 * 1024
IMAGE_ALIGNMENT = 64 * 1024
PROCESS_LIMIT = 512


def exact(read, address, size):
    if address < 0 or size <= 0 or address + size > 1 << 64:
        raise NativeStateError('invalid diagnostic memory span')
    data = bytes(read(address, size))
    if len(data) != size:
        raise NativeStateError('short diagnostic memory read')
    return data


def u64(read, address):
    return struct.unpack('<Q', exact(read, address, 8))[0]


def pe_identity(read, base):
    dos = exact(read, base, 64)
    if dos[:2] != b'MZ':
        raise NativeStateError('missing mapped MZ header')
    offset = struct.unpack_from('<I', dos, 60)[0]
    if not 64 <= offset <= 1024 * 1024:
        raise NativeStateError('invalid mapped PE offset')
    pe = exact(read, base + offset, 264)
    if pe[:4] != b'PE\0\0' or struct.unpack_from('<H', pe, 4)[0] != PeMachine.ARM64:
        raise NativeStateError('not a mapped ARM64 PE image')
    if struct.unpack_from('<H', pe, 20)[0] < 240 or struct.unpack_from('<H', pe, 24)[0] != PeOptionalHeader.PE32_PLUS:
        raise NativeStateError('invalid mapped PE32+ header')
    size = struct.unpack_from('<I', pe, 24 + 56)[0]
    if not 4 * 1024 * 1024 <= size <= 128 * 1024 * 1024:
        raise NativeStateError('invalid mapped NT image size')
    if struct.unpack_from('<I', pe, 24 + 108)[0] < 7:
        raise NativeStateError('mapped PE has no debug directory')
    debug, length = struct.unpack_from('<II', pe, 24 + 112 + 6 * 8)
    if not debug or not length or length % 28 or length > 64 * 28 or debug + length > size:
        raise NativeStateError('invalid mapped debug directory')
    entries = exact(read, base + debug, length)
    for offset in range(0, length, 28):
        kind, count, address = struct.unpack_from('<III', entries, offset + 12)
        if kind != PeDebugType.CODEVIEW:
            continue
        if not 25 <= count <= 4096 or address + count > size:
            raise NativeStateError('invalid mapped CodeView span')
        data = exact(read, base + address, count)
        if data[:4] != b'RSDS':
            continue
        pdb = data[24:].split(b'\0', 1)[0].decode('ascii', errors='strict')
        if pdb.rsplit('\\', 1)[-1].lower() != 'ntkrnlmp.pdb':
            continue
        return {'base': base, 'size': size, 'guid': str(uuid.UUID(bytes_le=data[4:20])),
                'age': struct.unpack_from('<I', data, 20)[0], 'pdb': pdb}
    raise NativeStateError('mapped image has no NT CodeView identity')


def kernel_pointer(address):
    return address >= 0xffff800000000000 and address < 1 << 64 and not address & 7


def collect_current_thread(read, state, tpidr, expected_teb=None, observed=None):
    """Return a validated identity; retain partial raw reads in observed on failure."""
    image = state['image']
    layout = LAYOUTS.get(image['guid'])
    if layout is None or image['age'] != layout.age:
        raise NativeStateError('no matching CPU symbol layout')
    if not 0 <= tpidr < 1 << 64:
        raise NativeStateError('invalid native TPIDR')
    # The actual NT exception prologue masks the low 12 TPIDR bits before
    # using x18 as PCR. PsGetCurrentProcess uses KTHREAD.ApcState.Process,
    # including an attached process, rather than the owning Process field.
    pcr = tpidr & -4096
    if not kernel_pointer(pcr):
        raise NativeStateError('invalid native PCR pointer')
    if observed is not None:
        observed['pcr'] = hex(pcr)
    thread = u64(read, pcr + layout.pcr_prcb + layout.prcb_thread)
    if observed is not None:
        observed['thread'] = hex(thread)
    if not kernel_pointer(thread):
        raise NativeStateError('invalid current-thread pointer')
    process = u64(read, thread + layout.thread_process)
    if observed is not None:
        observed['process'] = hex(process)
        observed['process_field'] = hex(thread + layout.thread_process)
    teb = u64(read, thread + layout.thread_teb)
    if observed is not None:
        observed['teb'] = hex(teb)
    identity = next((row for row in state['processes'] if row['address'] == hex(process)), None)
    if identity is None:
        if layout.idle_process_rva + 8 > image['size']:
            raise NativeStateError('idle symbol exceeds the validated image')
        idle = u64(read, int(image['base'], 16) + layout.idle_process_rva)
        if observed is not None:
            observed['idle_symbol'] = hex(int(image['base'], 16) + layout.idle_process_rva)
            observed['idle_process'] = hex(idle)
        if process != idle or not kernel_pointer(idle) or u64(read, idle + layout.pid):
            raise NativeStateError('current process is neither active nor the validated Idle process')
        name = exact(read, idle + layout.name, 15).split(b'\0', 1)[0]
        if name != b'Idle':
            raise NativeStateError('Idle process name did not validate')
        identity = {'address': hex(idle), 'pid': 0, 'name': 'Idle'}
    if u64(read, process + layout.pid) != identity['pid']:
        raise NativeStateError('current-process PID did not validate')
    if expected_teb is not None and teb != expected_teb:
        raise NativeStateError('current-thread TEB does not match native EL0 x18')
    return {'pcr': hex(pcr), 'thread': hex(thread), 'process': dict(identity), 'teb': hex(teb)}


def native_image(read, vbar):
    if not kernel_pointer(vbar):
        raise NativeStateError('VBAR is not a canonical aligned kernel address')
    anchor = vbar & -IMAGE_ALIGNMENT
    image = layout = None
    for distance in range(0, KERNEL_SEARCH_BYTES, IMAGE_ALIGNMENT):
        try:
            candidate = pe_identity(read, anchor - distance)
        except (OSError, NativeStateError, UnicodeError):
            continue
        if not candidate['base'] <= vbar < candidate['base'] + candidate['size']:
            continue
        selected = LAYOUTS.get(candidate['guid'])
        if selected is None or candidate['age'] != selected.age:
            raise NativeStateError(
                f"unsupported NT CodeView identity {candidate['guid']} age {candidate['age']} "
                f"at {candidate['base']:#x}; private fields were not read"
            )
        image, layout = candidate, selected
        break
    if image is None:
        raise NativeStateError('no mapped NT CodeView identity within the bounded VBAR window')
    if max(layout.active_head_rva + 16, layout.bugcheck_rva + 40) > image['size']:
        raise NativeStateError('symbol layout exceeds the validated image')
    return image, layout


def collect_native_bugcheck(read, vbar):
    image, layout = native_image(read, vbar)
    bugcheck = struct.unpack('<QQQQQ', exact(read, image['base'] + layout.bugcheck_rva, 40))
    return {'image': {**image, 'base': hex(image['base'])},
            'bugcheck': [hex(value) for value in bugcheck]}


def collect_native_state(read, vbar):
    image, layout = native_image(read, vbar)
    head = image['base'] + layout.active_head_rva
    node = u64(read, head)
    previous = head
    processes, seen = [], set()
    while node != head:
        if not kernel_pointer(node) or node in seen or len(seen) >= PROCESS_LIMIT:
            raise NativeStateError('invalid or unbounded active-process list')
        seen.add(node)
        following, backlink = struct.unpack('<QQ', exact(read, node, 16))
        if backlink != previous:
            raise NativeStateError('active-process backlink does not match')
        process = node - layout.links
        pid = u64(read, process + layout.pid)
        name = exact(read, process + layout.name, 15).split(b'\0', 1)[0].decode('ascii', errors='replace')
        if not name or pid >= 1 << 32:
            raise NativeStateError('invalid active-process identity')
        processes.append({'address': hex(process), 'pid': pid, 'name': name})
        previous, node = node, following
    if u64(read, head + 8) != previous or not any(row['pid'] == 4 and row['name'] == 'System' for row in processes):
        raise NativeStateError('active-process head or System process did not validate')
    bugcheck = struct.unpack('<QQQQQ', exact(read, image['base'] + layout.bugcheck_rva, 40))
    return {'image': {**image, 'base': hex(image['base'])}, 'processes': processes,
            'bugcheck': [hex(value) for value in bugcheck]}
