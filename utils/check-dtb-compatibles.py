#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check DTB compatibles against the drivers enabled by a kernel config."""
import argparse
import concurrent.futures
import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile

SOURCE_SUFFIXES = {'.c', '.h', '.dts', '.dtsi', '.dtso'}
HELPER_NODES = {
    'aliases',
    'chosen',
    'configurations',
    'memory',
    'options',
    'reserved-memory',
}


def normalized_compatible(value):
    match = re.fullmatch(r'qcom,([a-z0-9]+)-dwc3', value)
    return 'qcom,snps-dwc3' if match else value


def source_files(root):
    for path in sorted(root.rglob('*')):
        if path.is_file() and path.suffix in SOURCE_SUFFIXES:
            yield path


def string_literals(text):
    return re.findall(r'"([^"\\]*(?:\\.[^"\\]*)*)"', text)


def table_literals(text):
    values = set()
    for match in re.finditer(r'(?:of_match|OF_MATCH)[^=]*=\s*\{(.*?)\};', text, re.S):
        values.update(string_literals(match.group(1)))
    for macro in re.finditer(r'#define\s+\w+_MATCH\s*\(([^)]*)\)\s*(.*?)(?=^#define|\Z)',
                             text, re.M | re.S):
        body = macro.group(2)
        for literal in string_literals(body):
            values.add(literal)
    for macro in re.finditer(r'#define\s+\w+_SOC\s*\((\w+)\)\s*(.*?)(?=^#define|\Z)',
                             text, re.M | re.S):
        body = macro.group(2)
        prefix = re.search(r'"([^"]*)"\s+\w+', body)
        suffix = re.search(r'\w+\s+"([^"]*)"', body)
        if prefix and suffix:
            values.add(prefix.group(1) + suffix.group(1))
    return values


def file_compatible_index(item):
    root, path = item
    values = set()
    for value in table_literals(path.read_text(errors='replace')):
        values.add(normalized_compatible(value))
    return path.relative_to(root), values


def driver_compatible_index(root):
    index = {}
    files = [(root, path) for folder in ('kernel/drivers', 'kernel/arch')
             for path in source_files(root / folder)]
    with concurrent.futures.ProcessPoolExecutor(max_workers=min(8, os.cpu_count() or 1)) as pool:
        for file, values in pool.map(file_compatible_index, files, chunksize=32):
            for value in values:
                index.setdefault(value, set()).add(file)
    return index


def dtb_blob(path, tree):
    if path.suffix == '.dtb':
        return path.read_bytes()
    if path.suffix not in {'.dts', '.dtsi', '.dtso'}:
        raise ValueError(f'unsupported input {path}')
    dts_root = tree / 'arch' / 'arm64' / 'boot' / 'dts'
    qcom_root = dts_root / 'qcom'
    with tempfile.NamedTemporaryFile(mode='w+', suffix='.dts') as output:
        command = ['cpp', '-nostdinc', '-undef', '-D__DTS__', '-x', 'assembler-with-cpp',
                   '-I', str(tree / 'include'), '-I', str(dts_root),
                   '-I', str(qcom_root), '-I', str(path.parent),
                   '-I', str(tree / 'scripts' / 'dtc' / 'include-prefixes'), str(path)]
        result = subprocess.run(command, text=True, capture_output=True, check=True)
        output.write(result.stdout)
        output.flush()
        converted = subprocess.run(['dtc', '-I', 'dts', '-O', 'dtb', output.name],
                                   capture_output=True, check=True)
        return converted.stdout


class FdtNode:
    def __init__(self, name):
        self.name = name
        self.properties = {}
        self.children = []


def fdt_u32(blob, offset, end):
    if offset + 4 > end:
        raise ValueError('truncated FDT structure')
    return struct.unpack_from('>I', blob, offset)[0]


def fdt_align(offset):
    return (offset + 3) & ~3


def parse_fdt(blob):
    if len(blob) < 40:
        raise ValueError('truncated FDT header')
    (magic, total_size, struct_offset, strings_offset, _rsv_offset,
     _version, _last_version, _boot_cpu, strings_size,
     struct_size) = struct.unpack_from('>10I', blob)
    if magic != 0xd00dfeed:
        raise ValueError('not an FDT blob')
    if total_size > len(blob):
        raise ValueError('truncated FDT blob')
    struct_end = struct_offset + struct_size
    strings_end = strings_offset + strings_size
    if struct_end > total_size or strings_end > total_size:
        raise ValueError('invalid FDT block size')

    root = None
    stack = []
    offset = struct_offset
    while offset < struct_end:
        token = fdt_u32(blob, offset, struct_end)
        offset += 4
        if token == 1:
            name_end = blob.find(b'\0', offset, struct_end)
            if name_end < 0:
                raise ValueError('unterminated FDT node name')
            name = blob[offset:name_end].decode(errors='replace')
            offset = fdt_align(name_end + 1)
            node = FdtNode(name)
            if stack:
                stack[-1].children.append(node)
            elif root is None:
                root = node
            else:
                raise ValueError('multiple FDT roots')
            stack.append(node)
        elif token == 2:
            if not stack:
                raise ValueError('unbalanced FDT node')
            stack.pop()
        elif token == 3:
            length = fdt_u32(blob, offset, struct_end)
            name_offset = fdt_u32(blob, offset + 4, struct_end)
            offset += 8
            if not stack or offset + length > struct_end:
                raise ValueError('invalid FDT property')
            name_start = strings_offset + name_offset
            name_end = blob.find(b'\0', name_start, strings_end)
            if name_start >= strings_end or name_end < 0:
                raise ValueError('invalid FDT property name')
            name = blob[name_start:name_end].decode(errors='replace')
            stack[-1].properties[name] = blob[offset:offset + length]
            offset = fdt_align(offset + length)
        elif token == 4:
            continue
        elif token == 9:
            break
        else:
            raise ValueError(f'unknown FDT token {token}')
    if root is None or stack:
        raise ValueError('incomplete FDT tree')
    return root


def fdt_strings(value):
    if value is None:
        return []
    return [item.decode(errors='replace') for item in value.rstrip(b'\0').split(b'\0')
            if item]


def node_available(value):
    if value is None:
        return True
    status = fdt_strings(value)
    return bool(status) and status[0] in {'ok', 'okay'}


def helper_node(name):
    return name.startswith('__') or name.split('@', 1)[0] in HELPER_NODES


def device_compatibles(root):
    values = set()
    disabled = 0

    def walk(node, parent_enabled):
        nonlocal disabled
        for child in node.children:
            if helper_node(child.name):
                continue
            compatibles = fdt_strings(child.properties.get('compatible'))
            child_enabled = parent_enabled and node_available(child.properties.get('status'))
            if compatibles:
                if child_enabled:
                    values.update(compatibles)
                else:
                    disabled += 1
            walk(child, child_enabled)

    walk(root, True)
    return values, disabled


def linked_sources(build, tree, archiver):
    result = subprocess.run([archiver, 't', str(build / 'kernel.a')],
                            text=True, capture_output=True, check=True)
    sources = set()
    for member in result.stdout.splitlines():
        object_path = pathlib.Path(member)
        if not object_path.is_absolute():
            object_path = build / object_path
        sources.add(pathlib.Path(str(object_path.relative_to(build))[:-2]))
        dependency = object_path.with_suffix('.d')
        if dependency.is_file():
            for name in dependency.read_text().replace('\\\n', ' ').split()[1:]:
                path = pathlib.Path(name)
                try:
                    sources.add(path.relative_to(tree) if path.is_absolute() else path)
                except ValueError:
                    continue
    return sources


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('config', type=pathlib.Path)
    parser.add_argument('inputs', nargs='+', type=pathlib.Path,
                        help='DTBs or DTS/DTSI files to inspect')
    parser.add_argument('--dts-tree', type=pathlib.Path,
                        help='source tree used to expand DTS includes')
    parser.add_argument('--tree', type=pathlib.Path,
                        default=pathlib.Path(__file__).resolve().parents[1])
    parser.add_argument('--build-dir', type=pathlib.Path,
                        help='matching O= build containing kernel.a (default: config directory)')
    parser.add_argument('--ar', default='ar', help='archiver used to list kernel.a')
    args = parser.parse_args()
    args.tree = args.tree.resolve()
    build = (args.build_dir or args.config.parent).resolve()
    if not (build / 'kernel.a').is_file():
        parser.error('build kernel.a first and pass its O= directory with --build-dir')
    if args.config.read_bytes() != (build / '.config').read_bytes():
        parser.error('config must match the build .config')
    source_tree = args.dts_tree or args.tree
    index = driver_compatible_index(args.tree)
    linked = linked_sources(build, args.tree, args.ar)
    seen = set()
    source_count = 0
    disabled_count = 0
    missing = []
    for input_path in args.inputs:
        if not input_path.exists():
            parser.error(f'device-tree input does not exist: {input_path}')
        paths = [input_path] if input_path.is_file() else sorted(input_path.rglob('*'))
        for path in paths:
            if not path.is_file() or path.suffix not in SOURCE_SUFFIXES | {'.dtb'}:
                continue
            source_count += 1
            try:
                values, disabled = device_compatibles(parse_fdt(dtb_blob(path, source_tree)))
            except (OSError, subprocess.CalledProcessError, ValueError) as error:
                print(f'{path}: cannot decode: {error}', file=sys.stderr)
                return 1
            disabled_count += disabled
            for value in sorted(values):
                value = normalized_compatible(value)
                if value in seen:
                    continue
                seen.add(value)
                files = index.get(value, set())
                if not files:
                    print(f'UNMATCHED {value}')
                    continue
                if not (files & linked):
                    missing.append((value, sorted(files)))
                else:
                    print(f'ENABLED {value}: files={",".join(map(str, sorted(files & linked)))}')
    print(f'checked {source_count} sources')
    print(f'compatibles: {len(seen)}')
    print(f'driver-backed compatibles: {sum(value in index for value in seen)}')
    print(f'unmatched compatibles: {sum(value not in index for value in seen)}')
    print(f'disabled nodes: {disabled_count}')
    for value, files in sorted(missing):
        print(f'MISSING {value}: files={",".join(map(str, files))}')
    if not source_count:
        parser.error('no device-tree inputs found')
    return 1 if missing else 0


if __name__ == '__main__':
    sys.exit(main())
