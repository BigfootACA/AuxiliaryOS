# SPDX-License-Identifier: LGPL-3.0-or-later
"""Observe physical EBS or capture native Windows without changing guest state."""
import json
import os
from pathlib import Path
import subprocess
import sys
import struct

import gdb

sys.path.insert(0, str(Path(globals().get('__file__', 'utils/efi-windows/handoff-gdb.py')).resolve().parent))
from native_state import collect_current_thread, collect_native_bugcheck, collect_native_state, NativeStateError
from native_threads import collect_process_threads
from native_memory import lower_memory, stage1_memory, NativeMemoryError, PhysicalRamReader
from stopped_context import read_stopped_context
sys.path.insert(0, str(Path(__file__).resolve().parent))
from acpi_graph import (
    AcpiError,
    build_capture_contract,
    build_namespace_sidecar,
    sha256,
    validate_capture_limits,
)


directory = Path(os.environ['EFI_WINDOWS_DIRECTORY'])
expected_level = int(os.environ['EFI_WINDOWS_LEVEL'])
case_id = (directory / 'EFITEST.ID').read_text(encoding='ascii').strip()
symbols = {}
ARM64_DIRECT_MAP_BASE = 0xffff800000000000
ARM64_PAGE_SHIFT = 12
NATIVE_CONTEXT_MAGIC = 0x4158564350553031
MEMORY_MAP_OBSERVATION_LIMIT = 256
PAGE_ALLOCATION_OBSERVATION_LIMIT = 512
MAP_ALLOCATION_WINDOW_LIMIT = 16
MAP_ALLOCATION_TOTAL_LIMIT = 128
map_allocation_window = None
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


def _gdb_bytes(address_value, size):
    if size < 0 or size > 2 * 1024 * 1024:
        raise RuntimeError('ACPI observation range is outside the bounded reader')
    return bytes(gdb.selected_inferior().read_memory(int(address_value), size))


def _physical_bytes(address_value, size):
    if not address_value or address_value + size > 1 << 48:
        raise RuntimeError('ACPI physical range is invalid')
    return _gdb_bytes(ARM64_DIRECT_MAP_BASE + address_value, size)


def _u32(data, offset):
    return int.from_bytes(data[offset:offset + 4], 'little')


def _u64(data, offset):
    return int.from_bytes(data[offset:offset + 8], 'little')


def _write_binary(name, data):
    destination = directory / name
    if destination.exists():
        raise RuntimeError('refusing to overwrite ' + str(destination))
    destination.write_bytes(data)
    return name


def _signature(data):
    try:
        return data[:4].decode('ascii')
    except UnicodeDecodeError as error:
        raise RuntimeError('ACPI signature is not ASCII') from error


def _header_contract(nodes):
    for node in nodes:
        if node['kind'] == 'sdt' and len(node['data']) >= 36:
            data = node['data']
            return {
                'oem_revision': int.from_bytes(data[24:28], 'little'),
                'creator_revision': int.from_bytes(data[32:36], 'little'),
            }
    raise RuntimeError('ACPI header contract has no SDT')


def _graph_manifest(case, domain, generation, source, role, nodes, root, **metadata):
    rows = []
    counts = {}
    for index, node in enumerate(nodes):
        signature = node['signature']
        if node['kind'] == 'sdt':
            counts[signature] = counts.get(signature, 0) + 1
            instance = counts[signature]
        else:
            instance = 0
        filename = f'acpi-{role}-{index:02d}.bin'
        _write_binary(filename, node['data'])
        rows.append({
            'index': index, 'kind': node['kind'], 'signature': signature,
            'instance': instance, 'address': node['address'],
            'length': len(node['data']), 'sha256': sha256(node['data']),
            'file': filename, 'edges': node.get('edges', []),
        })
    manifest = {
        'schema_version': 1, 'case': case, 'domain_id': domain,
        'generation': generation, 'source': source, 'root': root,
        'nodes': rows,
    }
    manifest.update(metadata)
    save(f'acpi-{role}.json', manifest)


def _snapshot_graph(snapshot, domain, generation):
    """Serialize the private acpi_snapshot while its GDB stop point is live."""
    snapshot_type = snapshot.type.strip_typedefs()
    byte_offset = int(next(field for field in snapshot_type.fields() if field.name == 'bytes').bitpos) // 8
    graph = snapshot['graph']
    count = int(graph['count'])
    validate_capture_limits(36, int(domain['map_cache_count']), count)
    sizes = [int(graph['sizes'][index]) for index in range(2)]
    base = int(snapshot.address) + byte_offset
    nodes = []
    for index in range(count):
        node = graph['nodes'][index]
        kind = int(node['kind'])
        region = int(node['region'])
        offset = int(node['offset']) + (sizes[0] if region else 0)
        data = _gdb_bytes(base + offset, int(node['length']))
        if kind == 0:
            name = 'RSDP'
            node_kind = 'rsdp'
        elif kind == 1:
            name = ''.join(chr(int(node['signature'][offset])) for offset in range(4))
            node_kind = 'sdt'
        elif kind == 2:
            name = 'FACS'
            node_kind = 'facs'
        else:
            name = 'BGRT-image'
            node_kind = 'asset'
        nodes.append({'kind': node_kind, 'signature': name, 'address': int(node['source']), 'data': data, 'raw': node})
    root_table = int(graph['root_table'])
    root = int(graph['roots'][0]) if int(graph['root_count']) else root_table
    if root_table >= count:
        raise RuntimeError('ACPI snapshot root is outside its graph')
    # The first node is always RSDP; graph edges are reconstructed from the
    # saved bytes, never copied from a debugger-side declaration.
    by_address = {node['address']: index for index, node in enumerate(nodes)}
    for index, entry in enumerate(nodes):
        raw = entry['raw']
        edges = []
        for link, field in (('dsdt', 'dsdt'), ('facs', 'facs'), ('asset', 'asset')):
            target = int(raw[field])
            if target != 0xFFFF:
                if target >= count:
                    raise RuntimeError('ACPI snapshot edge is outside its graph')
                edges.append({'link': link, 'to': target})
        if index == 0:
            if root_table < count:
                edges.append({'link': 'xsdt', 'to': root_table})
        elif index == root_table:
            entry_count = max(0, (len(entry['data']) - 36) // (8 if bool(graph['root64']) else 4))
            for child in range(min(entry_count, int(graph['root_count']))):
                target = int(graph['roots'][child])
                if target < count:
                    edges.append({'link': 'entry', 'to': target})
        entry['edges'] = edges
    provenance = 'generated' if int(snapshot['provenance']) else 'incoming'
    _graph_manifest(case_id, domain, generation, provenance, 'kernel', nodes, 0,
                    header_contract=_header_contract(nodes))
    return nodes


def _write_aml_namespace(nodes):
    """Save the conservative namespace model for the captured AML bytes."""
    tables = [node['data'][36:] for node in nodes
              if node['signature'] in ('DSDT', 'SSDT')]
    sidecar = build_namespace_sidecar(tables)
    save('aml-namespace.json', sidecar)
    return sidecar


def _write_acpi_checker_inputs(source, nodes, sidecar):
    """Publish production checker inputs before the Windows proof arrives."""
    if source not in ('generated', 'incoming'):
        raise RuntimeError('ACPI source provenance is missing')
    devices = {row['path']: row for row in sidecar.get('devices', [])}
    try:
        features, checks = build_capture_contract(nodes, devices)
        resources = {'schema_version': 1, 'source': 'captured', 'checks': checks}
        case = {
            'schema_version': 1, 'profile': 'qemu-winpe', 'case': case_id,
            'source_expected': source, 'features': features,
            'input_sha256': {}, 'resource_contract': 'captured',
        }
        if source == 'generated':
            case['header_contract'] = _header_contract(nodes)
    except (AcpiError, KeyError, TypeError, ValueError) as error:
        reason = str(error)
        resources = {
            'schema_version': 1, 'source': 'captured', 'checks': [],
            'error': reason,
        }
        case = {
            'schema_version': 1, 'profile': 'qemu-winpe', 'case': case_id,
            'source_expected': source,
            'features': {'pci_ecam': False, 'iort_dma': False, 'csrt_hal': False,
                         'kd': False, 'spcr': False, 'pptt': False, 'bgrt': False},
            'input_sha256': {}, 'resource_contract': 'unavailable',
            'resource_contract_error': reason,
        }
    save('acpi-case.json', case)
    save('acpi-resources.json', resources)


def _efi_acpi_address(domain):
    acpi_guid = (0x8868E871, 0xE4F1, 0x11D3, (0xBC, 0x22, 0x00, 0x80, 0xC7, 0x3C, 0x88, 0x81))
    count = int(domain['configuration_count'])
    for index in range(min(count, 16)):
        guid = domain['configuration_guids'][index]
        if (int(guid['data1']), int(guid['data2']), int(guid['data3']), tuple(int(guid['data4'][i]) for i in range(8))) == acpi_guid:
            return int(domain['configuration_addresses'][index])
    raise RuntimeError('EFI ACPI configuration entry is missing')


def _efi_graph(domain, key):
    rsdp_address = _efi_acpi_address(domain)
    rsdp = _physical_bytes(rsdp_address, 36)
    if rsdp[:8] != b'RSD PTR ' or rsdp[15] < 2 or not _u64(rsdp, 24):
        raise RuntimeError('EFI ACPI RSDP is invalid')
    nodes = [{'kind': 'rsdp', 'signature': 'RSDP', 'address': rsdp_address, 'data': rsdp, 'edges': []}]
    by_address = {rsdp_address: 0}

    def add(address, kind='sdt', signature=None):
        if address in by_address:
            return by_address[address]
        if len(nodes) >= 72:
            raise RuntimeError('EFI ACPI graph has too many nodes')
        if kind == 'asset':
            header = _physical_bytes(address, 14)
            length = int.from_bytes(header[2:6], 'little')
            minimum = 54
        else:
            header = _physical_bytes(address, 36 if kind == 'sdt' else 8)
            length = _u32(header, 4)
            minimum = 36 if kind == 'sdt' else 64
        if length < minimum or length > 1024 * 1024:
            raise RuntimeError('EFI ACPI table length is invalid')
        data = _physical_bytes(address, length)
        if kind == 'sdt':
            actual = _signature(data)
            if signature and actual != signature:
                raise RuntimeError('EFI ACPI signature changed during capture')
            name = actual
        elif kind == 'facs':
            name = 'FACS'
        else:
            name = 'BGRT-image'
        index = len(nodes)
        by_address[address] = index
        nodes.append({'kind': kind, 'signature': name, 'address': address, 'data': data, 'edges': []})
        return index

    rsdt_address = _u32(rsdp, 16)
    if rsdt_address:
        add(rsdt_address, signature='RSDT')
    xsdt_address = _u64(rsdp, 24)
    xsdt_index = add(xsdt_address, signature='XSDT')
    nodes[0]['edges'].append({'link': 'xsdt', 'to': xsdt_index})
    xsdt = nodes[xsdt_index]['data']
    if (len(xsdt) - 36) % 8:
        raise RuntimeError('EFI XSDT length is not aligned')
    validate_capture_limits(len(xsdt), int(domain['map_cache_count']), len(nodes))
    for offset in range(36, len(xsdt), 8):
        target = _u64(xsdt, offset)
        child_data = _physical_bytes(target, 36)
        signature = _signature(child_data)
        if signature in ('XSDT', 'RSDT', 'DSDT', 'FACS', 'FPDT', 'UEFI', 'BERT'):
            continue
        child = add(target, signature=signature)
        nodes[xsdt_index]['edges'].append({'link': 'entry', 'to': child})
    for node in list(nodes):
        if node['signature'] == 'FACP':
            data = node['data']
            dsdt = _u64(data, 140) if len(data) >= 148 and _u64(data, 140) else _u32(data, 40)
            facs = _u64(data, 132) if len(data) >= 140 and _u64(data, 132) else _u32(data, 36)
            node['edges'].append({'link': 'dsdt', 'to': add(dsdt, signature='DSDT')})
            if facs:
                node['edges'].append({'link': 'facs', 'to': add(facs, 'facs')})
        elif node['signature'] == 'BGRT' and len(node['data']) >= 56 and _u64(node['data'], 40):
            node['edges'].append({'link': 'asset', 'to': add(_u64(node['data'], 40), 'asset')})
    table = gdb.lookup_type('efi_execution_tables')
    tables_pa = int(domain['tables'])
    system_offset = int(next(field for field in table.fields() if field.name == 'system').bitpos) // 8
    config_offset = int(next(field for field in table.fields() if field.name == 'configuration').bitpos) // 8
    system_data = _physical_bytes(tables_pa + system_offset, gdb.lookup_type('efi_system_table').sizeof)
    configuration_count = int(domain['configuration_count'])
    if configuration_count > 16:
        raise RuntimeError('EFI configuration table count exceeds the limit')
    config_data = _physical_bytes(tables_pa + config_offset, configuration_count * gdb.lookup_type('efi_configuration_table').sizeof)
    _write_binary('acpi-efi-system.bin', system_data)
    _write_binary('acpi-efi-config.bin', config_data)
    descriptors = []
    descriptor_count = int(domain['map_cache_count'])
    for index in range(descriptor_count):
        descriptor = domain['map_cache'][index]
        descriptors.append({'type': int(descriptor['type']), 'pa': int(descriptor['physical_start']['uintn']), 'pages': int(descriptor['pages']), 'attributes': int(descriptor['attribute'])})
    memory_data = b''.join(struct.pack('<I4xQQQQ', row['type'], row['pa'], 0, row['pages'], row['attributes']) for row in descriptors)
    _write_binary('acpi-efi-memory.bin', memory_data)
    _write_binary('acpi-efi-memory-key.bin', struct.pack('<Q', key))
    last_memory_map_key = int(domain['last_memory_map_key'])
    map_cache_key = int(domain['map_cache_key'])
    inventory_version = int(domain['map_cache_inventory_version'])
    if last_memory_map_key != key or map_cache_key != key:
        raise RuntimeError('EFI memory map key is not the ExitBootServices key')
    save('acpi-efi-ebs.json', {
        'schema_version': 1,
        'domain_id': int(domain['id']),
        'phase': 'ExitBootServices',
        'get_memory_map_key': last_memory_map_key,
        'last_memory_map_key': last_memory_map_key,
        'exit_boot_services_key': key,
        'map_cache_key': map_cache_key,
        'inventory_version': inventory_version,
        'descriptor_count': len(descriptors),
        'memory_map_sha256': sha256(memory_data),
    })
    kernel_manifest = json.loads((directory / 'acpi-kernel.json').read_text(encoding='utf-8'))
    source = kernel_manifest['source']
    _graph_manifest(case_id, int(domain['id']), int(domain['generation']), source, 'efi', nodes, 0,
                    system_pa=tables_pa + system_offset, config_pa=tables_pa + config_offset,
                    ebs_key=key, memory_map=descriptors, memory_map_key=key,
                    memory_map_file='acpi-efi-memory.bin',
                    ebs_record_file='acpi-efi-ebs.json',
                    header_contract=kernel_manifest.get('header_contract'))


def trace_snapshot(storage, counter, capacity):
    count = int(gdb.Value(address(counter)).cast(gdb.lookup_type('uint64_t').pointer()).dereference())
    records = gdb.Value(address(storage)).cast(gdb.lookup_type('efi_service_trace_record').pointer())
    rows = []
    for index in range(max(0, count - capacity), count):
        record = records[index % capacity]
        row = {key: int(record[key]) for key in (
            'sequence', 'call', 'domain', 'task', 'image', 'pc', 'lr', 'handoff_status',
            'handoff_error', 'timestamp', 'memory_map_key', 'inventory_version', 'blocking_task',
        )}
        row.update({key: str(record[key]) for key in ('service', 'phase', 'handoff_stage', 'blocking_reason')})
        first, last = record['arguments'].type.range()
        row['arguments'] = [int(record['arguments'][index]) for index in range(first, last + 1)]
        rows.append(row)
    return {'count': count, 'records': rows}


def traces():
    for storage, counter, capacity in (('trace_records', 'trace_sequence', 1024), ('handoff_trace_records', 'handoff_trace_sequence', 128)):
        try:
            data = read_stopped_context(gdb, lambda: trace_snapshot(storage, counter, capacity))
        except (gdb.error, gdb.GdbError, TypeError, ValueError) as error:
            data = {'read_error': str(error)}
        save(storage + '.json', data)


def scheduler_snapshot(owner):
    data = {'address': hex(int(owner.address))}
    try:
        data.update({key: str(owner[key]) for key in ('state', 'queue_kind')})
        data.update({key: int(owner[key]) for key in ('wake_at', 'switches', 'runtime_ms', 'run_started_ms')})
        data.update({key: bool(owner[key]) for key in ('timed_queued', 'need_resched', 'handoff_frozen', 'handoff_waitable')})
        data['oncpu'] = hex(int(owner['oncpu']))
        waiting = owner['waiting']
        if int(waiting):
            name = waiting['name']
            data['waiting'] = {
                'address': hex(int(waiting)),
                'name': name.string(length=128).split('\0', 1)[0] if int(name) else None,
                'generation': int(waiting['generation']),
            }
        else:
            data['waiting'] = None
        if int(owner['oncpu']):
            data['saved_stack_skipped'] = 'task owns a CPU; use its live CPU registers and backtrace'
            return data
        context = owner['ctx']
        if int(context['arch']) != int(gdb.parse_and_eval('ARCH_ARM64')):
            data['saved_stack_skipped'] = 'saved context is not ARM64'
            return data
        frame = context['arm64']
        data['saved_registers'] = {key: hex(int(frame[key])) for key in ('sp', 'fp', 'lr', 'elr', 'spsr')}
        low, length = int(owner['stack']), int(owner['stack_len'])
        high = low + length
        data['stack_range'] = [hex(low), hex(high)]
        if not low or length < 16 or high > 1 << 64 or not low <= int(frame['sp']) < high:
            data['saved_stack_skipped'] = 'invalid saved stack bounds or SP'
            return data
        pc, fp = int(frame['elr']), int(frame['fp'])
        frames = data['saved_frames'] = []
        frames.append({'pc': hex(pc), 'symbol': gdb.execute(f'info symbol {pc:#x}', to_string=True).strip()})
        data['saved_stack_stop'] = 'frame limit'
        for _ in range(23):
            if fp & 15 or not low <= fp <= high - 16:
                data['saved_stack_stop'] = 'frame pointer outside owned stack or unaligned'
                break
            pair = bytes(gdb.selected_inferior().read_memory(fp, 16))
            following, link = int.from_bytes(pair[:8], 'little'), int.from_bytes(pair[8:], 'little')
            if link:
                pc = link - 4
                frames.append({'pc': hex(pc), 'symbol': gdb.execute(f'info symbol {pc:#x}', to_string=True).strip()})
            if following <= fp:
                data['saved_stack_stop'] = 'end of monotonic frame chain'
                break
            fp = following
    except (gdb.error, TypeError, ValueError) as error:
        data['read_error'] = str(error)
    return data


def allocator_snapshot():
    result = {}
    for name in ('free_pages_count', 'total_pages_count'):
        try:
            result[name] = read_stopped_context(
                gdb, lambda: int(gdb.Value(address(name)).cast(gdb.lookup_type('size_t').pointer()).dereference())
            )
        except (gdb.error, gdb.GdbError, TypeError, ValueError) as error:
            result[name + '_error'] = str(error)
    return result


def efi_threads():
    """Read stopped kernel objects; never call into the target or change state."""
    selected = gdb.selected_thread()
    errors = []
    for cpu in gdb.selected_inferior().threads():
        cpu.switch()
        try:
            node = gdb.Value(address('sched_tasks')).cast(gdb.lookup_type('list').pointer().pointer()).dereference()
            task_type = gdb.lookup_type('task')
            task_offset = int(gdb.parse_and_eval('(size_t)&((task*)0)->all'))
            rows, seen = [], set()
            while int(node) and int(node) not in seen and len(seen) < 4096:
                seen.add(int(node))
                owner = gdb.Value(int(node) - task_offset).cast(task_type.pointer()).dereference()
                binding = owner['exec_binding']
                if int(binding) and int(binding['ops']) == address('efi_execution_ops'):
                    image = binding.cast(gdb.lookup_type('efi_execution').pointer()).dereference()
                    row = {'task': int(owner['pid']), 'domain': int(image['domain']['id']), 'logical_cpu': str(image['arm64_cpu'])}
                    row['scheduler'] = scheduler_snapshot(owner)
                    shared = image['arm64_translation_state']
                    if int(shared):
                        row['shared_translation'] = str(shared['translation']['registers'])
                    thread = image['el1']
                    if int(thread):
                        row['frontend_state'] = str(thread['state'])
                        vcpu = thread['vcpu']
                        if str(vcpu['vm']['info']['kind']) == 'VIRT_ENGINE_ARM64_NVHE':
                            backend = vcpu['backend'].cast(gdb.lookup_type('arm64_native_vcpu').pointer())
                            region = backend['context'].cast(gdb.lookup_type('struct mm_pinned_region').pointer())
                            # Native context RAM uses mm_pinned_alloc, with the
                            # ARM64 kernel's standard linear physical alias.
                            if not int(region['range']) and int(region['pages']):
                                physical = int(region['pages']['pfn']) << ARM64_PAGE_SHIFT
                                context_type = gdb.lookup_type('native_vcpu_context')
                                context = gdb.Value(ARM64_DIRECT_MAP_BASE + physical).cast(context_type.pointer()).dereference()
                                if int(context['magic']) == NATIVE_CONTEXT_MAGIC and int(context['size']) == context_type.sizeof:
                                    row['context_physical'] = hex(physical)
                                    row['backend_state'] = str(context['guest'])
                                    row['backend_registers'] = {
                                        key: hex(int(context['guest'][key])) for key in ('pc', 'pstate', 'sp_el0', 'sp_el1')
                                    }
                                    row['backend_sysregs'] = {
                                        field.name: hex(int(context['guest']['sys'][field.enumval]))
                                        for field in gdb.lookup_type('arm64_native_sysreg').fields()
                                        if field.name != 'NATIVE_SYSREG_COUNT'
                                    }
                                    row['backend_exit'] = {key: hex(int(context[key])) for key in ('exit', 'esr', 'far', 'hpfar', 'vector')}
                    rows.append(row)
                node = node['next']
            selected.switch()
            return {'threads': rows, 'visited_tasks': len(seen)}
        except (gdb.error, TypeError, ValueError) as error:
            errors.append(str(error))
    selected.switch()
    return {'threads': [], 'read_errors': errors}


def guest_exception_snapshot(image):
    """Read the exception frame retained by the stopped fault caller."""
    frame = gdb.newest_frame()
    errors = []
    for _ in range(20):
        if frame is None:
            break
        try:
            context = frame.read_var('context')
            if int(context['arch']) == int(gdb.parse_and_eval('ARCH_ARM64')):
                cpu = context['arm64']
                data = {key: hex(int(cpu[key])) for key in ('sp', 'elr', 'spsr', 'esr', 'far')}
                data['registers'] = [hex(int(cpu['gregs'][index])) for index in range(31)]
                try:
                    data['instruction'] = hex(read_map_word(image, int(cpu['elr'])) & 0xffffffff)
                except (gdb.error, TypeError, ValueError) as error:
                    data['instruction_error'] = str(error)
                return data
        except (gdb.error, TypeError, ValueError) as error:
            errors.append(str(error))
        frame = frame.older()
    return {'read_errors': errors, 'missing': 'no retained cpu_context in fault callers'}


def windows_state(cpus):
    selected = gdb.selected_thread()
    errors = []

    def read(address, size):
        try:
            return bytes(gdb.selected_inferior().read_memory(address, size))
        except gdb.error as error:
            raise OSError(str(error)) from error

    try:
        for thread in gdb.selected_inferior().threads():
            thread.switch()
            try:
                crash = collect_native_bugcheck(read, word('VBAR_EL1'))
                try:
                    state = collect_native_state(read, word('VBAR_EL1'))
                except (OSError, NativeStateError) as error:
                    return {**crash, 'process_error': str(error), 'observed_thread': thread.num}
                state['observed_thread'] = thread.num
                state['process_threads'] = collect_process_threads(read, state)
                physical = None
                try:
                    physical = PhysicalRamReader(gdb.execute, json.loads(os.environ.get('EFI_WINDOWS_RAM_RANGES', '[]')))
                except (NativeMemoryError, TypeError, ValueError):
                    pass

                threads = {entry.num: entry for entry in gdb.selected_inferior().threads()}
                for cpu in cpus:
                    observed = cpu['current_thread_observed'] = {}
                    try:
                        threads[cpu['thread']].switch()
                        registers = cpu['registers']

                        def kernel_read(address, size):
                            try:
                                return read(address, size)
                            except OSError:
                                if physical is None:
                                    raise
                                result = stage1_memory(
                                    physical, int(registers['TTBR0_EL1'], 16), int(registers['TTBR1_EL1'], 16),
                                    int(registers['TCR_EL1'], 16), address, size,
                                )
                                return bytes.fromhex(result['bytes'])

                        pcr = int(cpu['registers']['TPIDR_EL1'], 16)
                        teb = int(cpu['registers']['x18'], 16) if not int(cpu['registers']['cpsr'], 16) & 15 else None
                        cpu['current_thread'] = collect_current_thread(kernel_read, state, pcr, teb, observed)
                    except (gdb.error, NativeMemoryError, NativeStateError, OSError, ValueError, KeyError) as error:
                        cpu['current_thread_error'] = str(error)
                return state
            except (gdb.error, NativeStateError, OSError, ValueError) as error:
                errors.append(str(error))
    finally:
        selected.switch()
    return {'read_errors': errors}


def native_lower_memory(cpus):
    try:
        ranges = json.loads(os.environ.get('EFI_WINDOWS_RAM_RANGES', '[]'))
        physical = PhysicalRamReader(gdb.execute, ranges)
    except (NativeMemoryError, TypeError, ValueError) as error:
        return {'read_error': str(error)}
    for cpu in cpus:
        registers = cpu['registers']
        try:
            if int(registers['cpsr'], 16) & 15:
                continue
            if not int(registers['SCTLR_EL1'], 16) & 1:
                raise NativeMemoryError('native stage1 MMU is disabled')
            ttbr, tcr = (int(registers[key], 16) for key in ('TTBR0_EL1', 'TCR_EL1'))
            for source, name, alignment in (('pc', 'code', 64), ('sp', 'stack', 16), ('x10', 'operand_x10', 16)):
                try:
                    address = int(registers[source], 16) & -alignment
                    cpu[name + '_memory'] = lower_memory(physical, ttbr, tcr, address, 128)
                except (gdb.error, NativeMemoryError, ValueError, KeyError) as error:
                    cpu[name + '_memory_error'] = str(error)
        except (NativeMemoryError, ValueError, KeyError) as error:
            cpu['lower_memory_error'] = str(error)
    return {'physical_ram': ranges}


def capture(label, image=None):
    data = {'label': label, 'cpus': []}
    data['allocator'] = allocator_snapshot()
    snapshot = directory / (label + '.ppm')
    try:
        if snapshot.exists():
            raise RuntimeError('refusing to overwrite the stopped framebuffer')
        monitor_path = str(snapshot).replace('\\', '\\\\').replace('"', '\\"')
        gdb.execute(f'monitor screendump "{monitor_path}"', to_string=True)
        if not snapshot.is_file():
            raise RuntimeError('the monitor did not create a stopped framebuffer')
        data['framebuffer'] = snapshot.name
    except (gdb.error, OSError, RuntimeError) as error:
        data['framebuffer_error'] = str(error)
    selected = gdb.selected_thread()
    for thread in gdb.selected_inferior().threads():
        thread.switch()
        cpu = {'thread': thread.num, 'registers': {}}
        for name in (
            'pc', 'sp', 'cpsr', 'ELR_EL1', 'ESR_EL1', 'FAR_EL1', 'VBAR_EL1', 'SCTLR_EL1', 'TCR_EL1', 'TTBR0_EL1', 'TTBR1_EL1',
            'ELR_EL2', 'ESR_EL2', 'FAR_EL2', 'HCR_EL2', 'ID_AA64ISAR0_EL1', 'ID_AA64ISAR1_EL1', 'TPIDR_EL1',
            'MAIR_EL1', 'MDSCR_EL1', 'MDCR_EL2', 'CPTR_EL2', 'CNTHCTL_EL2', 'CNTKCTL_EL1',
        ) + tuple(f'x{index}' for index in range(31)):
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
    if label in ('interrupted', 'native', 'kernel-panic'):
        data['efi_threads'] = efi_threads()
    if label == 'native':
        pending_path = directory / 'pending-mmu.json'
        pending = json.loads(pending_path.read_text()) if pending_path.is_file() else {}
        if pending.get('psci'):
            try:
                physical = PhysicalRamReader(gdb.execute, json.loads(os.environ.get('EFI_WINDOWS_RAM_RANGES', '[]')))
                slots = []
                layout = pending['psci']
                for index in range(layout['count']):
                    raw = physical(layout['slots'] + index * layout['stride'], 80)
                    slots.append(dict(zip(('mpidr', 'entry', 'context', 'state', 'level', 'result', 'calls',
                                           'header', 'fault_esr', 'fault_elr'),
                                          (int.from_bytes(raw[offset:offset + 8], 'little') for offset in range(0, 80, 8)))))
                data['psci'] = slots
            except (gdb.error, OSError, NativeMemoryError, TypeError, ValueError) as error:
                data['psci_error'] = str(error)
        data['windows_state'] = windows_state(data['cpus'])
        data['native_memory'] = native_lower_memory(data['cpus'])
        if os.environ.get('EFI_WINDOWS_DUMP_NATIVE') == '1':
            dump = directory / 'native-memory.elf'
            if dump.exists():
                raise RuntimeError('refusing to overwrite the native memory dump')
            gdb.execute(f'monitor dump-guest-memory "{dump}"', to_string=True)
            data['memory_dump'] = dump.name
    if image is not None:
        data['domain'] = int(image['domain']['id'])
        data['logical_cpu'] = str(image['arm64_cpu'])
        if label == 'efi-abort':
            data['guest_exception'] = guest_exception_snapshot(image)
        if int(image['el1']):
            data['native_cpu'] = str(image['el1']['state'])
    save(label + '.json', data)
    (directory / (label + '-registers.txt')).write_text(gdb.execute('thread apply all info all-registers', to_string=True))
    (directory / (label + '-stacks.txt')).write_text(gdb.execute('thread apply all bt 20', to_string=True))
    if not (directory / 'trace_records.json').exists() and label != 'native':
        traces()


class Continuation(gdb.Breakpoint):
    def __init__(self, pc, level):
        self.pc = pc
        self.level = level
        super().__init__(f'*{pc:#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)

    def stop(self):
        self.enabled = False
        if word('pc') != self.pc or word('cpsr') & 15 != (9 if self.level == 2 else 5):
            capture('wrong-level')
        else:
            save('handoff.json', {'level': self.level, 'loader_level': self.level, 'pc': hex(word('pc')), 'pstate': hex(word('cpsr'))})
            gdb.write(f'PHY_HANDOFF_LEVEL_PASS: loader EL{self.level}, physical EL{self.level} PC={self.pc:#x}\n')
        return True


class Preparation(gdb.Breakpoint):
    def stop(self):
        self.enabled = False
        handoff = gdb.parse_and_eval('(kexec_arm64_handoff*)$x0').dereference()
        target = handoff['plan']['target']
        exit = handoff['plan']['context'].cast(gdb.lookup_type('efi_boot_exit').pointer()).dereference()
        loader_level = int(exit['image']['arm64_cpu']['level'])
        if loader_level not in (1, 2) or int(target['level']) != loader_level or expected_level not in (0, loader_level):
            capture('wrong-plan')
            return True
        traces()
        psci = None
        if int(handoff['psci_bsp']):
            slot = gdb.Value(int(handoff['psci_bsp']) + ARM64_DIRECT_MAP_BASE).cast(gdb.lookup_type('kexec_psci_slot').pointer()).dereference()
            header = gdb.Value(int(slot['header']) + ARM64_DIRECT_MAP_BASE).cast(gdb.lookup_type('kexec_psci_header').pointer()).dereference()
            psci = {'slots': int(header['slots']), 'count': int(header['count']), 'stride': gdb.lookup_type('kexec_psci_slot').sizeof}
        save('pending-mmu.json', {
            'level': int(target['level']), 'pc': hex(int(target['pc'])), 'sp': hex(int(target['sp'])),
            'psci': psci,
            'mmu': {field.name: int(handoff['mmu'][field.name]) for field in handoff['mmu'].type.fields()},
            'el2': {field.name: int(handoff['el2'][field.name]) for field in handoff['el2'].type.fields()},
        })
        self.continuation = Continuation(int(target['pc']), loader_level)
        return False


class AcpiMaterialization(gdb.Breakpoint):
    """Capture the pinned snapshot at the provider's private stop point."""
    def stop(self):
        try:
            domain = gdb.Value(word('x0')).cast(gdb.lookup_type('efi_domain').pointer()).dereference()
            snapshot = gdb.Value(word('x1')).cast(gdb.lookup_type('acpi_snapshot').pointer()).dereference()
            generation = word('x2')
            nodes = _snapshot_graph(snapshot, int(domain['id']), generation)
            sidecar = _write_aml_namespace(nodes)
            source = os.environ.get('EFI_WINDOWS_ACPI')
            _write_acpi_checker_inputs(source, nodes, sidecar)
            save('acpi-kernel-observed.json', {
                'domain_id': int(domain['id']), 'generation': generation,
                'source': json.loads((directory / 'acpi-kernel.json').read_text())['source'],
            })
        except (gdb.error, gdb.GdbError, OSError, RuntimeError, TypeError, ValueError, KeyError) as error:
            save('acpi-kernel-error.json', {'error': str(error)})
        return False


class AcpiEbsObservation(gdb.Breakpoint):
    """Capture the same domain's physical EFI graph at the final map key."""
    def stop(self):
        try:
            domain = gdb.Value(word('x0')).cast(gdb.lookup_type('efi_domain').pointer()).dereference()
            key = word('x1')
            _efi_graph(domain, key)
            save('acpi-efi-observed.json', {'domain_id': int(domain['id']), 'key': key})
        except (gdb.error, gdb.GdbError, OSError, RuntimeError, TypeError, ValueError, KeyError) as error:
            save('acpi-efi-error.json', {'error': str(error)})
        return False


class RetainedSnapshot(gdb.Breakpoint):
    def stop(self):
        binding = gdb.Value(word('x0')).cast(gdb.lookup_type('efi_retained_binding').pointer()).dereference()
        domain = binding['domain'].dereference()
        state = binding['runtime']['state'].dereference()

        def descriptors(values, count):
            return [{
                'type': int(values[i]['type']),
                'physical': hex(int(values[i]['physical_start']['uintn'])),
                'virtual': hex(int(values[i]['virtual_start']['uintn'])),
                'pages': int(values[i]['pages']), 'attributes': hex(int(values[i]['attribute'])),
            } for i in range(count)]

        save('retained-before-ebs.json', {
            'domain': int(domain['id']),
            'state': hex(int(state.address) - ARM64_DIRECT_MAP_BASE),
            'state_bytes': state.type.sizeof,
            'state_offsets': {field.name: field.bitpos // 8 for field in state.type.fields()},
            'descriptor_bytes': gdb.lookup_type('efi_memory_descriptor').sizeof,
            'fields': {name: int(state[name]) for name in (
                'phase', 'code', 'code_bytes', 'wrappers', 'runtime', 'system', 'stubs',
                'memory_count', 'event_count', 'fixup_count',
            )},
            'runtime_map': descriptors(state['memory'], int(state['memory_count'])),
            'memory_map': descriptors(domain['map_cache'], int(domain['map_cache_count'])),
        })
        self.enabled = False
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


class FunctionStacks(gdb.Breakpoint):
    """Capture a few real callers using the already owned debugger."""
    def __init__(self, name):
        self.name = name
        self.hits = 0
        super().__init__(f'*{address(name):#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)

    def stop(self):
        self.hits += 1
        with (directory / f'function-stack-{self.hits}.txt').open('x') as output:
            output.write(self.name + '\n')
            try:
                owner = gdb.parse_and_eval('((cpu*)$TPIDR_EL1)->task')
                output.write(f'Task {int(owner["pid"])} {owner["name"].string()}\n')
            except (gdb.error, TypeError, ValueError) as error:
                output.write('Task lookup: ' + str(error) + '\n')
            output.write(gdb.execute('bt 24', to_string=True))
        if self.hits >= 8:
            self.enabled = False
        return False


class FunctionMarker(gdb.Breakpoint):
    def stop(self):
        self.enabled = False
        self.sampling = FunctionStacks(os.environ['EFI_WINDOWS_STACK_FUNCTION'])
        return False


def read_map_word(image, virtual):
    state = image['arm64_translation_state']
    if str(image['arm64_cpu']['level']) == 'ARM64_EMULATED_LEVEL_EL2':
        state = image['arm64_el2_translation_state']
    if int(state) and not bool(state['native_active']):
        node = image['domain']['mm']['areas']
        offset = int(gdb.parse_and_eval('(size_t)&((vm_area*)0)->node'))
        area_type = gdb.lookup_type('vm_area').pointer()
        seen = set()
        while int(node) and int(node) not in seen and len(seen) < 4096:
            seen.add(int(node))
            area = gdb.Value(int(node) - offset).cast(area_type).dereference()
            start, end = int(area['start']), int(area['end'])
            if start <= virtual < end and end - virtual >= 8 and int(area['pinned']) and int(area['offset']) >= 0:
                pin = area['pinned'].cast(gdb.lookup_type('struct mm_pinned_region').pointer()).dereference()
                if int(pin['range']):
                    physical = int(pin['range']['start']) << ARM64_PAGE_SHIFT
                else:
                    physical = int(pin['pages']['pfn']) << ARM64_PAGE_SHIFT
                if physical + int(area['offset']) == start:
                    address = ARM64_DIRECT_MAP_BASE + virtual
                    return int.from_bytes(bytes(gdb.selected_inferior().read_memory(address, 8)), 'little')
            node = node['next']
    return int.from_bytes(bytes(gdb.selected_inferior().read_memory(virtual, 8)), 'little')


class MapAllocationWindow(gdb.Breakpoint):
    """Sample real allocator callers between sizing and buffered map queries."""
    def __init__(self):
        self.calls = self.query = self.window_calls = 0
        super().__init__(f'*{address("alloc_pages_limit_flags"):#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
        self.enabled = False

    def begin(self, query):
        self.query, self.window_calls = query, 0
        self.enabled = self.calls < MAP_ALLOCATION_TOTAL_LIMIT

    def stop(self):
        self.calls += 1
        self.window_calls += 1
        record = {
            'query': self.query, 'allocation': self.calls, 'order': word('x0'),
            'flags': hex(word('x1')), 'maximum_pfn': hex(word('x2')),
            'stack': gdb.execute('bt 16', to_string=True),
        }
        try:
            owner = gdb.parse_and_eval('((cpu*)$TPIDR_EL1)->task')
            record.update({'task': int(owner['pid']), 'name': owner['name'].string()})
        except (gdb.error, TypeError, ValueError) as error:
            record['task_error'] = str(error)
        with (directory / 'map-window-allocations.jsonl').open('a') as output:
            output.write(json.dumps(record) + '\n')
        if self.window_calls >= MAP_ALLOCATION_WINDOW_LIMIT or self.calls >= MAP_ALLOCATION_TOTAL_LIMIT:
            self.enabled = False
        return False


class MemoryMapResult(gdb.Breakpoint):
    def __init__(self, pc, stack, image, record):
        self.stack = stack
        self.image = image
        self.record = record
        super().__init__(f'*{pc:#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)

    def stop(self):
        if word('sp') != self.stack:
            return False
        self.enabled = False
        self.record['status'] = hex(word('x0'))
        for name, address in self.record['outputs'].items():
            try:
                self.record[name] = read_map_word(self.image, address)
            except (gdb.error, TypeError, ValueError) as error:
                self.record[name + '_error'] = str(error)
        with (directory / 'memory-map-observed.jsonl').open('a') as output:
            output.write(json.dumps(self.record) + '\n')
        if map_allocation_window is not None and self.record['buffer'] == '0x0':
            map_allocation_window.begin(self.record['call'])
        return False


class MemoryMapObserver(gdb.Breakpoint):
    def __init__(self):
        self.calls = 0
        self.results = []
        super().__init__(f'*{address("efi_service_memory_map"):#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)

    def stop(self):
        if map_allocation_window is not None:
            map_allocation_window.enabled = False
        self.calls += 1
        if self.calls >= MEMORY_MAP_OBSERVATION_LIMIT:
            self.enabled = False
        try:
            image = gdb.Value(word('x0')).cast(gdb.lookup_type('efi_execution').pointer()).dereference()
            arguments = gdb.Value(word('x1')).cast(gdb.lookup_type('uint64_t').pointer())
            values = [int(arguments[index]) for index in range(5)]
            size = read_map_word(image, values[0])
            record = {
                'call': self.calls, 'capacity': size, 'buffer': hex(values[1]),
                'caller': hex(word('x30')),
                'outputs': {'required': values[0], 'key': values[2], 'stride': values[3]},
            }
            self.results.append(MemoryMapResult(word('x30'), word('sp'), image, record))
        except (gdb.error, TypeError, ValueError) as error:
            with (directory / 'memory-map-observed.jsonl').open('a') as output:
                output.write(json.dumps({'call': self.calls, 'read_error': str(error)}) + '\n')
        return False


class PageAllocationResult(gdb.Breakpoint):
    def __init__(self, pc, stack, pointer, record):
        self.stack = stack
        self.pointer = pointer
        self.record = record
        super().__init__(f'*{pc:#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)

    def stop(self):
        if word('sp') != self.stack:
            return False
        self.enabled = False
        self.record['status'] = hex(word('x0'))
        if word('x0'):
            self.record['allocator'] = allocator_snapshot()
        try:
            self.record['result_address'] = int.from_bytes(bytes(gdb.selected_inferior().read_memory(self.pointer, 8)), 'little')
        except (gdb.error, TypeError, ValueError) as error:
            self.record['read_error'] = str(error)
        with (directory / 'page-allocations-observed.jsonl').open('a') as output:
            output.write(json.dumps(self.record) + '\n')
        return False


class PageAllocationObserver(gdb.Breakpoint):
    def __init__(self):
        self.calls = 0
        self.results = []
        super().__init__(f'*{address("efi_domain_allocate_pages"):#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)

    def stop(self):
        self.calls += 1
        if self.calls >= PAGE_ALLOCATION_OBSERVATION_LIMIT:
            self.enabled = False
        record = {'call': self.calls}
        try:
            domain = gdb.Value(word('x0')).cast(gdb.lookup_type('efi_domain').pointer()).dereference()
            pointer = word('x4')
            requested = int.from_bytes(bytes(gdb.selected_inferior().read_memory(pointer, 8)), 'little')
            record.update({
                'domain': int(domain['id']), 'policy': word('x1'), 'memory_type': word('x2'),
                'pages': word('x3'), 'requested_address': requested, 'caller': hex(word('x30')),
            })
            self.results.append(PageAllocationResult(word('x30'), word('sp'), pointer, record))
        except (gdb.error, TypeError, ValueError) as error:
            record['read_error'] = str(error)
            with (directory / 'page-allocations-observed.jsonl').open('a') as output:
                output.write(json.dumps(record) + '\n')
        return False


if os.environ.get('EFI_WINDOWS_CAPTURE_ONLY') == '1':
    capture('native')
else:
    if os.environ.get('EFI_WINDOWS_ACPI') in ('generated', 'incoming'):
        acpi_materialization = AcpiMaterialization(
            f'*{address("efi_acpi_test_observe"):#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True,
        )
        acpi_ebs = AcpiEbsObservation(
            f'*{address("efi_acpi_test_observe_ebs"):#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True,
        )
    preparation = Preparation('*kexec_arm64_enter', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
    abort = Abort('*efi_execution_abort', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
    panic = Panic(f'*{address("panic"):#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
    if os.environ.get('EFI_WINDOWS_RETAINED_OBSERVE') == '1':
        retained_snapshot = RetainedSnapshot(
            f'*{address("efi_execution_retained_activate"):#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True,
        )
    if os.environ.get('EFI_WINDOWS_STACK_FUNCTION'):
        function_marker = FunctionMarker(f'*{address("efi_el1_run"):#x}', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
    if os.environ.get('EFI_WINDOWS_MAP_OBSERVE') == '1':
        if os.environ.get('EFI_WINDOWS_MAP_ALLOCATIONS') == '1':
            map_allocation_window = MapAllocationWindow()
        memory_map_observer = MemoryMapObserver()
    if os.environ.get('EFI_WINDOWS_ALLOC_OBSERVE') == '1':
        page_allocation_observer = PageAllocationObserver()
    gdb.execute('continue')
    if not any((directory / name).exists() for name in ('handoff.json', 'efi-abort.json', 'kernel-panic.json', 'wrong-level.json', 'wrong-plan.json')):
        capture('interrupted')
