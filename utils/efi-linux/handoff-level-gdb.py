# SPDX-License-Identifier: LGPL-3.0-or-later
"""Observe the real physical continuation, without modifying kernel code."""
import gdb


class Continuation(gdb.Breakpoint):
    def __init__(self, target, level):
        self.target = target
        self.level = level
        super().__init__(f'*{target:#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)

    def stop(self):
        self.enabled = False
        mode = int(gdb.parse_and_eval('$cpsr')) & 15
        pc = int(gdb.parse_and_eval('$pc'))
        if mode != (9 if self.level == 2 else 5) or pc != self.target:
            gdb.write(f'Physical continuation mismatch: PC={pc:#x} mode={mode:#x} expected EL{self.level}\n')
        else:
            gdb.write(f'PHY_HANDOFF_LEVEL_PASS: EL{self.level} PC={pc:#x} PSTATE={int(gdb.parse_and_eval("$cpsr")):#x}\n')
        return True


class Preparation(gdb.Breakpoint):
    def __init__(self, level):
        self.level = level
        self.continuation = None
        # Stop at the actual AAPCS64 entry, before x0 can be reused by a prologue.
        super().__init__('*kexec_arm64_enter', internal=True)

    def stop(self):
        self.enabled = False
        try:
            handoff = gdb.parse_and_eval('(kexec_arm64_handoff*)$x0')
            target = handoff['plan']['target']
            if int(target['level']) != self.level:
                raise gdb.GdbError(f'physical plan selected EL{int(target["level"])} instead of EL{self.level}')
            pc = int(target['pc'])
            gdb.write(f'Physical continuation planned: EL{self.level} PC={pc:#x} SP={int(target["sp"]):#x}\n')
            self.continuation = Continuation(pc, self.level)
            return False
        except gdb.error as error:
            gdb.write(f'Physical continuation capture failed: {error}\n')
            return True


class VerifyHandoff(gdb.Command):
    def __init__(self):
        super().__init__('verify-handoff-level', gdb.COMMAND_STATUS)

    def invoke(self, argument, from_tty):
        del from_tty
        if argument not in ('1', '2'):
            raise gdb.GdbError('Usage: verify-handoff-level 1|2')
        self.preparation = Preparation(int(argument))


VerifyHandoff()
