# SPDX-License-Identifier: LGPL-3.0-or-later
"""Read bounded native thread waits using exact ARM64 NT symbol layouts."""
from dataclasses import dataclass
from enum import IntEnum
import struct

from native_state import LAYOUTS, NativeStateError, exact, kernel_pointer, u64


class NtThreadState(IntEnum):
    Initialized = 0
    Ready = 1
    Running = 2
    Standby = 3
    Terminated = 4
    Waiting = 5
    Transition = 6
    DeferredReady = 7
    GateWaitObsolete = 8
    WaitingForProcessInSwap = 9


class NtWaitReason(IntEnum):
    Executive = 0
    FreePage = 1
    PageIn = 2
    PoolAllocation = 3
    DelayExecution = 4
    Suspended = 5
    UserRequest = 6
    WrExecutive = 7
    WrFreePage = 8
    WrPageIn = 9
    WrPoolAllocation = 10
    WrDelayExecution = 11
    WrSuspended = 12
    WrUserRequest = 13
    WrSpare0 = 14
    WrQueue = 15
    WrLpcReceive = 16
    WrLpcReply = 17
    WrVirtualMemory = 18
    WrPageOut = 19
    WrRendezvous = 20
    WrKeyedEvent = 21
    WrTerminated = 22
    WrProcessInSwap = 23
    WrCpuRateControl = 24
    WrCalloutStack = 25
    WrKernel = 26
    WrResource = 27
    WrPushLock = 28
    WrMutex = 29
    WrQuantumEnd = 30
    WrDispatchInt = 31
    WrPreempted = 32
    WrYieldExecution = 33
    WrFastMutex = 34
    WrGuardedMutex = 35
    WrRundown = 36
    WrAlertByThreadId = 37
    WrDeferredPreempt = 38
    WrPhysicalFault = 39
    WrIoRing = 40
    WrMdlCache = 41
    WrRcu = 42
    MaximumWaitReason = 43


@dataclass(frozen=True)
class ThreadLayout:
    head: int
    links: int
    cid: int
    owner: int
    state: int
    wait_reason: int
    cycles: int
    kernel_time: int
    user_time: int
    stack: int


# Original V4 ARM64 public type records 1d0e/1c35/1cde, enum records
# 33f3/2acc. Original PsGetThreadId/ProcessId/Process accessors agree.
# ETHREAD's process list uses +558; KTHREAD's separate +318 list is not it.
THREAD_LAYOUTS = {
    ('519f2d94-e56b-2d1b-0904-11bb997fe5af', 1): ThreadLayout(
        head=0x360, links=0x558, cid=0x4e8, owner=0x240, state=0x17c,
        wait_reason=0x2a3, cycles=0x48, kernel_time=0x2ac, user_time=0x2fc, stack=0x58,
    ),
}
THREAD_LIMIT = 32
THREAD_PROCESS_LIMIT = 8


def process_threads(read, identity, process_layout, layout, limit):
    result = {**identity, 'threads': []}
    try:
        process = int(identity['address'], 16)
        if not kernel_pointer(process) or u64(read, process + process_layout.pid) != identity['pid']:
            raise NativeStateError('thread-list process PID did not validate')
        name = exact(read, process + process_layout.name, 15).split(b'\0', 1)[0].decode('ascii', errors='replace')
        if name != identity['name']:
            raise NativeStateError('thread-list process name did not validate')
        head = previous = process + layout.head
        result['head'] = hex(head)
        node = u64(read, head)
        seen = set()
        while node != head:
            if not kernel_pointer(node) or node in seen:
                raise NativeStateError('invalid or cyclic native thread list')
            if len(seen) >= limit:
                result['truncated'] = True
                return result
            seen.add(node)
            following, backlink = struct.unpack('<QQ', exact(read, node, 16))
            if backlink != previous:
                raise NativeStateError('native thread backlink does not match')
            thread = node - layout.links
            if not kernel_pointer(thread) or u64(read, thread + layout.owner) != process:
                raise NativeStateError('native thread owner does not match its process')
            pid, tid = struct.unpack('<QQ', exact(read, thread + layout.cid, 16))
            if pid != identity['pid'] or not 0 < tid < 1 << 32:
                raise NativeStateError('native thread CID did not validate')
            state = NtThreadState(exact(read, thread + layout.state, 1)[0])
            wait = None
            if state == NtThreadState.Waiting:
                reason = exact(read, thread + layout.wait_reason, 1)[0]
                try:
                    wait_name = NtWaitReason(reason).name
                except ValueError:
                    wait_name = None
                wait = {'value': reason, 'name': wait_name}
            result['threads'].append({
                'address': hex(thread), 'tid': tid, 'state': state.name, 'wait_reason': wait,
                'cycles': u64(read, thread + layout.cycles), 'kernel_stack': hex(u64(read, thread + layout.stack)),
                'teb': hex(u64(read, thread + process_layout.thread_teb)),
                'kernel_time': struct.unpack('<I', exact(read, thread + layout.kernel_time, 4))[0],
                'user_time': struct.unpack('<I', exact(read, thread + layout.user_time, 4))[0],
            })
            previous, node = node, following
        if u64(read, head + 8) != previous:
            raise NativeStateError('native thread-list tail does not match')
    except (OSError, NativeStateError, ValueError) as error:
        result['read_error'] = str(error)
    return result


def collect_process_threads(read, state, names=('cmd.exe', 'wmic.exe', 'wmiprvse.exe'), limit=THREAD_LIMIT):
    image = state.get('image', {})
    layout = THREAD_LAYOUTS.get((image.get('guid'), image.get('age')))
    process_layout = LAYOUTS.get(image.get('guid'))
    if layout is None or process_layout is None or image.get('age') != process_layout.age:
        return {'available': False, 'reason': 'no exact native thread symbol layout'}
    if not 0 < limit <= THREAD_LIMIT:
        raise ValueError('invalid native thread observation limit')
    selected = {name.casefold() for name in names}
    processes = [row for row in state['processes'] if row['name'].casefold() in selected]
    return {
        'available': True, 'processes_truncated': len(processes) > THREAD_PROCESS_LIMIT,
        'processes': [process_threads(read, row, process_layout, layout, limit) for row in processes[:THREAD_PROCESS_LIMIT]],
    }
