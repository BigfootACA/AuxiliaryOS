# SPDX-License-Identifier: LGPL-3.0-or-later
"""Read live KVM/native/VGIC state through trusted kernel frames."""
import gdb

kernel_types = {}


def integer(value):
    return int(value)


def hexadecimal(value):
    return f'{integer(value):#x}'


def physical_object(address, name):
    address = integer(address)
    if address < 0xffff800000000000:
        raise gdb.GdbError(f'expected kernel linear pointer: {address:#x}')
    pointer = gdb.Value(address - 0xffff800000000000).cast(kernel_types[name].pointer())
    return pointer.dereference()


class GuestMemory:
    """Resolve stack reads through this VM's actual Stage-2 ownership."""
    physical_mask = 0x0000fffffffff000
    linear_base = 0xffff800000000000

    def __init__(self, native, state):
        owner = physical_object(native['vm'], 'struct arm64_native_vm')
        self.stage2 = physical_object(owner['stage2'], 'struct arm64_stage2')
        self.state = state
        self.inferior = gdb.selected_inferior()
        self.words = {}

    def physical_bytes(self, address):
        if address not in self.words:
            self.words[address] = self.inferior.read_memory(address, 8).tobytes()
        return self.words[address]

    def physical(self, address):
        bits = 64 - (integer(self.stage2['control']) & 63)
        if address < 0 or address >= 1 << bits:
            raise gdb.GdbError(f'guest IPA exceeds Stage-2: {address:#x}')
        table = integer(self.stage2['root']) - self.linear_base
        first = integer(self.stage2['first_level'])
        for level in range(first, 4):
            shift = 12 + (3 - level) * 9
            entries = integer(self.stage2['root_entries']) if level == first else 512
            descriptor = int.from_bytes(self.physical_bytes(table + ((address >> shift) & (entries - 1)) * 8), 'little')
            if not descriptor & 1:
                break
            output = descriptor & self.physical_mask
            if level == 3 or not descriptor & 2:
                return output | (address & ((1 << shift) - 1))
            table = output
        raise gdb.GdbError(f'unmapped guest IPA {address:#x}')

    def guest_word(self, address):
        physical = self.physical(address)
        raw = self.physical_bytes(physical)
        big_endian = integer(self.state['sys'][int(gdb.parse_and_eval('NATIVE_SCTLR'))]) & (1 << 25)
        return int.from_bytes(raw, 'big' if big_endian else 'little')

    def virtual(self, address):
        controls = self.state['sys']
        if not integer(controls[int(gdb.parse_and_eval('NATIVE_SCTLR'))]) & 1:
            return address
        tcr = integer(controls[int(gdb.parse_and_eval('NATIVE_TCR'))])
        upper = bool(address & (1 << 63))
        granule = (tcr >> (30 if upper else 14)) & 3
        if granule != (2 if upper else 0):
            raise gdb.GdbError('guest stack does not use 4K pages')
        bits = 64 - ((tcr >> (16 if upper else 0)) & 63)
        if not 25 <= bits <= 48:
            raise gdb.GdbError('unsupported guest stack VA width')
        first = 4 - ((bits - 12 + 8) // 9)
        root = 'NATIVE_TTBR1' if upper else 'NATIVE_TTBR0'
        table = integer(controls[int(gdb.parse_and_eval(root))]) & self.physical_mask
        for level in range(first, 4):
            shift = 12 + (3 - level) * 9
            descriptor = self.guest_word(table + ((address >> shift) & 511) * 8)
            if not descriptor & 1:
                break
            output = descriptor & self.physical_mask
            if level == 3 or not descriptor & 2:
                return output | (address & ((1 << shift) - 1))
            table = output
        raise gdb.GdbError(f'unmapped guest VA {address:#x}')

    def virtual_bytes(self, address, size):
        result = bytearray()
        while size:
            physical = self.physical(self.virtual(address))
            count = min(size, 4096 - (physical & 4095), 4096 - (address & 4095))
            result.extend(self.inferior.read_memory(physical, count).tobytes())
            address += count
            size -= count
        return bytes(result)

    def stack(self, frame=None):
        if frame is None:
            frame = integer(self.state['x'][29])
        seen = set()
        for depth in range(24):
            if not frame or frame in seen or frame & 15:
                return
            seen.add(frame)
            location = self.virtual(frame)
            previous = self.guest_word(location)
            link = self.guest_word(location + 8)
            gdb.write(f'  FRAME{depth} fp={frame:#x} lr={link:#x}\n')
            frame = previous

    def tasks(self, linux):
        symbol = linux.lookup_global_symbol('init_task')
        if symbol is None:
            raise gdb.GdbError('Linux init_task symbol missing')
        task_type = gdb.lookup_type('struct task_struct')
        offsets = {field.name: field.bitpos // 8 for field in task_type.fields() if field.name}
        first = integer(symbol.value().address)
        address = first
        seen = set()
        for _ in range(256):
            if address in seen:
                break
            seen.add(address)
            data = self.virtual_bytes(address, task_type.sizeof)
            task = gdb.Value(data, task_type)
            name = data[offsets['comm']:offsets['comm']+16].split(b'\0', 1)[0].decode(errors='replace')
            gdb.write(
                f' TASK pid={task["pid"]} comm={name} state={task["__state"]} '
                f'on_cpu={task["on_cpu"]} on_rq={task["on_rq"]} '
                f'nvcsw={task["nvcsw"]} nivcsw={task["nivcsw"]}\n'
            )
            if integer(task['pid']) == 1:
                saved = task['thread']['cpu_context']
                gdb.write(f'  SAVED pc={hexadecimal(saved["pc"])} sp={hexadecimal(saved["sp"])} fp={hexadecimal(saved["fp"])}\n')
                if not integer(task['on_cpu']):
                    self.stack(integer(saved['fp']))
                registers = gdb.lookup_type('struct pt_regs')
                location = integer(task['stack']) + 16384 - registers.sizeof
                user = gdb.Value(self.virtual_bytes(location, registers.sizeof), registers)
                gdb.write(f'  USER pc={hexadecimal(user["pc"])} sp={hexadecimal(user["sp"])} x8={hexadecimal(user["regs"][8])}\n')
            address = integer(task['tasks']['next']) - offsets['tasks']


class KvmSnapshot(gdb.Command):
    def __init__(self):
        super().__init__('kvm-snapshot', gdb.COMMAND_STATUS)

    def invoke(self, argument, from_tty):
        del from_tty
        arguments = gdb.string_to_argv(argument)
        linux_path = None
        if '--linux' in arguments:
            marker = arguments.index('--linux')
            if marker + 2 != len(arguments):
                raise gdb.GdbError('Usage: kvm-snapshot [VM_ADDRESS] [--linux ELF]')
            linux_path = arguments[marker+1]
            arguments = arguments[:marker]
        for name in ('kvm_vm', 'kvm_cpu', 'struct virt_vcpu', 'struct arm64_native_vm',
                     'struct arm64_native_vcpu', 'struct arm64_stage2', 'mm_pinned_region',
                     'struct page', 'native_vcpu_context', 'struct arm_vgic', 'vgic_cpu'):
            kernel_types[name] = gdb.lookup_type(name)
        original = gdb.selected_thread()
        owners = set(int(value, 0) for value in arguments)
        if not owners:
            owners = self.find_owners()
        linux = None
        if linux_path:
            quoted = linux_path.replace('\\', '\\\\').replace('"', '\\"')
            gdb.execute(f'add-symbol-file "{quoted}"', to_string=True)
            linux = gdb.objfiles()[-1]
        try:
            response = gdb.execute('maintenance packet Qqemu.PhyMemMode:1', to_string=True)
            if 'OK' not in response:
                raise gdb.GdbError('QEMU physical debugger reads unavailable')
            self.snapshot(owners, linux)
        finally:
            gdb.execute('maintenance packet Qqemu.PhyMemMode:0', to_string=True)
            if original is not None:
                original.switch()

    def find_owners(self):
        owners = set()
        for thread in gdb.selected_inferior().threads():
            thread.switch()
            frame = gdb.newest_frame()
            for _ in range(64):
                if frame is None:
                    break
                if (frame.name() or '') in ('kvm_run_cpu', 'kvm_cpu_prepare', 'kvm_timer_poll', 'kvm_sysreg_exit'):
                    try:
                        cpu = frame.read_var('cpu')
                        owner = cpu['owner']
                        owners.add(integer(owner))
                        break
                    except (gdb.error, ValueError):
                        pass
                try:
                    frame = frame.older()
                except gdb.error:
                    break
        return owners

    def snapshot(self, owners, linux):
        context_type = kernel_types['native_vcpu_context'].pointer()
        registers = [
            (label, integer(gdb.parse_and_eval(name))) for label, name in
            [('sctlr', 'NATIVE_SCTLR'), ('tcr', 'NATIVE_TCR'), ('ttbr0', 'NATIVE_TTBR0'),
             ('ttbr1', 'NATIVE_TTBR1'), ('vctl', 'NATIVE_CNTV_CTL'), ('vval', 'NATIVE_CNTV_CVAL'),
             ('elr', 'NATIVE_ELR'), ('esr', 'NATIVE_ESR')]
        ]
        for address in owners:
            owner = physical_object(address, 'kvm_vm')
            memory = None
            gdb.write(f'KVM VM {address:#x} active_runs={owner["active_runs"]}\n')
            for index in range(integer(owner['info']['max_vcpus'])):
                cpu_address = integer(owner['cpus'][index])
                if not cpu_address:
                    continue
                cpu = physical_object(cpu_address, 'kvm_cpu')
                core = physical_object(cpu['core'], 'struct virt_vcpu')
                native_address = integer(core['backend'])
                native = physical_object(native_address, 'struct arm64_native_vcpu')
                pinned = physical_object(native['context'], 'mm_pinned_region')
                page = physical_object(pinned['pages'], 'struct page')
                physical = integer(page['pfn']) << 12
                context = gdb.Value(physical).cast(context_type).dereference()
                state = context['guest']
                if memory is None:
                    memory = GuestMemory(native, state)
                gdb.write(
                    f' CPU{index} native={native_address:#x} context-PA={physical:#x} '
                    f'PC={hexadecimal(state["pc"])} PSTATE={hexadecimal(state["pstate"])} '
                    f'ESR={hexadecimal(context["esr"])} exit={context["exit"]} power={cpu["power"]} '
                    f'waiting={cpu["waiting"]} lines={cpu["interrupt_lines"]}\n'
                )
                gdb.write(
                    '  SYS ' + ' '.join(
                        f'{name}={hexadecimal(state["sys"][slot])}' for name, slot in registers
                    ) + '\n'
                )
                gdb.write('  X ' + ' '.join(f'x{reg}={hexadecimal(state["x"][reg])}' for reg in (0, 1, 2, 19, 20, 21, 29, 30)) + '\n')
                try:
                    GuestMemory(native, state).stack()
                except (gdb.error, gdb.GdbError) as error:
                    gdb.write(f'  Guest stack: {error}\n')
                if not integer(owner['vgic']):
                    continue
                gic = physical_object(owner['vgic'], 'struct arm_vgic')
                controller = physical_object(gic['cpus'][index], 'vgic_cpu')
                gdb.write(
                    f'  GIC control={hexadecimal(controller["control"])} pmr={controller["pmr"]} '
                    f'apr0={hexadecimal(controller["apr"][0])} apr1={hexadecimal(controller["apr"][1])} '
                    f'irq={controller["irq_output"]} fiq={controller["fiq_output"]}\n'
                )
                for irqid in range(32):
                    irq = controller['local'][irqid]
                    if not any(integer(irq[field]) for field in ('line', 'active', 'pending', 'sources')):
                        continue
                    gdb.write(
                        f'   IRQ{irqid} ' + ' '.join(
                            f'{field}={irq[field]}' for field in
                            ('enabled', 'group1', 'line', 'pending', 'sources', 'active',
                             'active_source', 'priority', 'active_priority', 'dropped')
                        ) + '\n'
                    )
            if linux is not None and memory is not None:
                try:
                    memory.tasks(linux)
                except (gdb.error, gdb.GdbError) as error:
                    gdb.write(f' Linux tasks: {error}\n')


KvmSnapshot()
