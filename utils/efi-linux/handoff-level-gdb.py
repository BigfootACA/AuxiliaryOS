# SPDX-License-Identifier: LGPL-3.0-or-later
"""Observe the real physical continuation, without modifying kernel code."""
import gdb


class ServiceReturn(gdb.Breakpoint):
    def __init__(self, pc, level):
        self.level = level
        super().__init__(f'*{pc:#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
        gdb.write(f'EFI_EBS_RETURN_GUARD_ARMED: PC={pc:#x}\n')

    def stop(self):
        if int(gdb.parse_and_eval('$x0')):
            return False
        mode = int(gdb.parse_and_eval('$cpsr')) & 15
        if mode == (9 if self.level == 2 else 5):
            return False
        gdb.write(f'EFI_EBS_EARLY_SUCCESS: PC={int(gdb.parse_and_eval("$pc")):#x} mode={mode:#x}\n')
        return True


class ServiceEntry(gdb.Breakpoint):
    def __init__(self, level):
        self.level = level
        self.returns = {}
        super().__init__('*efi_service_boot_exit', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)

    def stop(self):
        context = gdb.parse_and_eval('(cpu_context*)$x2')['arm64']
        if int(context['x1']):
            pc = int(context['lr'])
            if pc not in self.returns:
                self.returns[pc] = ServiceReturn(pc, self.level)
        return False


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
        super().__init__('*kexec_arm64_enter', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)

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
        fields = argument.split()
        if not fields or fields[0] not in ('1', '2') or len(fields) > 2 or (len(fields) == 2 and fields[1] != 'service-return'):
            raise gdb.GdbError('Usage: verify-handoff-level 1|2 [service-return]')
        self.preparation = Preparation(int(fields[0]))
        if len(fields) == 2:
            self.service = ServiceEntry(int(fields[0]))


VerifyHandoff()
