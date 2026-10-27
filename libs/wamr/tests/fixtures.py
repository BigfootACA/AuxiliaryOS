#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Small binary fixtures; no WASI SDK or generated upstream files required."""
import pathlib
import sys

out = pathlib.Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)


def u32(n):
    b = bytearray()
    while n >= 128:
        b.append((n & 127) | 128)
        n >>= 7
    return bytes(b + bytes([n]))


def section(n, body):
    return bytes([n]) + u32(len(body)) + body


def name(s):
    s = s.encode() if isinstance(s, str) else s
    return u32(len(s)) + s


def split_sections(data):
    result = []
    pos = 8
    while pos < len(data):
        start = pos
        section_id = data[pos]
        pos += 1
        size = 0
        shift = 0
        while True:
            byte = data[pos]
            pos += 1
            size |= (byte & 0x7f) << shift
            shift += 7
            if not byte & 0x80:
                break
        end = pos + size
        if end > len(data):
            raise ValueError("section extends past fixture")
        result.append((section_id, data[start:end]))
        pos = end
    return result


def insert_after(data, section_id, encoded_section):
    sections = split_sections(data)
    for index, (current_id, _) in enumerate(sections):
        if current_id == section_id:
            sections.insert(index + 1, (encoded_section[0], encoded_section))
            return data[:8] + b''.join(raw for _, raw in sections)
    raise ValueError(f"section {section_id} not found")


def replace_section(data, section_id, body):
    sections = split_sections(data)
    for index, (current_id, raw) in enumerate(sections):
        if current_id == section_id:
            sections[index] = (section_id, section(section_id, body))
            return data[:8] + b''.join(raw for _, raw in sections)
    raise ValueError(f"section {section_id} not found")


def padded_u32(value):
    if value >= 128:
        raise ValueError("fixture value does not fit padded one-byte LEB")
    return bytes([value | 0x80, 0])


def padded_section(section_id, body):
    return bytes([section_id]) + padded_u32(len(body)) + body


def padded_name(value):
    value = value.encode() if isinstance(value, str) else value
    return padded_u32(len(value)) + value


def padded_module():
    custom = padded_name('audit') + b'\0'
    types = padded_u32(1) + b'\x60' + padded_u32(0) + padded_u32(1) + b'\x7f'
    functions = padded_u32(1) + padded_u32(0)
    exports = padded_u32(1) + padded_name('script_main') + b'\0' + padded_u32(0)
    code_body = padded_u32(0) + b'\x41\0\x0b'
    code = padded_u32(1) + padded_u32(len(code_body)) + code_body
    return (b'\0asm\1\0\0\0' + padded_section(0, custom)
            + padded_section(1, types) + padded_section(3, functions)
            + padded_section(7, exports) + padded_section(10, code))


def module(code=b'\x41\x00\x0b', *, entry='script_main', params=b'', result=b'\x7f',
           mem=None, start=False, hook=None, imports=False, extra=b'', table=None,
           table_count=1, functions=None, elements=None, globals_=0, segment=None):
    funcs = functions or [code]
    data = b'\0asm\1\0\0\0' + section(1, b'\x01\x60' + u32(len(params)) + params
                                       + u32(len(result)) + result)
    if imports:
        data += section(2, b'\x01' + name('env') + name('secret') + b'\0\0')
    data += section(3, u32(len(funcs)) + b'\0' * len(funcs))
    if table is not None:
        data += section(4, u32(table_count)
                        + (b'\x70\0' + u32(table)) * table_count)
    if mem is not None:
        data += section(5, b'\x01' + mem)
    if globals_:
        data += section(6, u32(globals_)
                        + (b'\x7f\0\x41\0\x0b') * globals_)
    exports = name(entry) + b'\0\0'
    if hook:
        exports += name(hook) + b'\0\0'
    data += section(7, u32(2 if hook else 1) + exports)
    if start:
        data += section(8, b'\0')
    if elements is not None:
        data += section(9, elements)
    data += section(10, u32(len(funcs)) + b''.join(
        u32(len(body) + 1) + b'\0' + body for body in funcs))
    if segment is not None:
        data += section(11, b'\x01\0\x41\0\x0b' + u32(len(segment)) + segment)
    return data + extra


cases = {
    'ok': module(),
    'padded-leb': padded_module(),
    'custom-between': insert_after(module(), 1, section(0, name('audit') + b'\0')),
    'empty-imports': insert_after(module(), 1, section(2, padded_u32(0))),
    'hidden-import': replace_section(
        module(imports=True), 2,
        b'\0' + name('env') + name('secret') + b'\0\0'),
    'nonzero': module(b'\x41\x07\x0b'),
    'missing': module(entry='other'),
    'param': module(params=b'\x7f'),
    'i64': module(b'\x42\0\x0b', result=b'\x7e'),
    'void': module(b'\x0b', result=b''),
    'loop': module(b'\x03\x40\x0c\0\x0b\x00\x0b'),
    'bulk-loop': module(
        b'\x03\x40\x41\0\x41\0\x41\x80\x80\x80\x10'
        b'\xfc\x0b\0\x0c\0\x0b\x41\0\x0b',
        mem=b'\x01' + u32(512) + u32(512)),
    'bulk-fill': module(
        b'\x41\0\x41\0\x41\x80\x80\x80\x10\xfc\x0b\0\x41\0\x0b',
        mem=b'\x01' + u32(512) + u32(512)),
    'bulk-copy': module(
        b'\x41\0\x41\x01\x41\xff\xff\xff\x0f\xfc\x0a\0\0\x41\0\x0b',
        mem=b'\x01' + u32(512) + u32(512)),
    'calls': module(functions=[b'\x10\x01\x0b', b'\x03\x40\x0c\0\x0b\x00\x0b']),
    'indirect': module(b'\x03\x40\x41\0\x11\0\0\x1a\x0c\0\x0b\x00\x0b',
                       table=1, elements=b'\x01\0\x41\0\x0b\x01\x01',
                       functions=[b'\x03\x40\x41\0\x11\0\0\x1a\x0c\0\x0b\x00\x0b',
                                  b'\x41\0\x0b']),
    'recursive': module(b'\x10\0\x0b'),
    'trap': module(b'\x00\x0b'),
    # f32.nearest(2.5) == 2, f32.trunc(-2.5) == -2.
    'float-round': module(b'\x43\0\0\x20\x40\x90\xa8\x41\x02\x6b'
                          b'\x43\0\0\x20\xc0\x8f\xa8\x41\x02\x6a\x72\x0b'),
    'start': module(b'\x03\x40\x0c\0\x0b\x0b', result=b'', start=True),
    'ctors': module(hook='__wasm_call_ctors'),
    'post': module(hook='__post_instantiate'),
    'initialize': module(hook='_initialize'),
    'nul-hook': module(hook=b'__wasm_call_ctors\0suffix'),
    'import': module(imports=True),
    'large-memory': module(mem=b'\0' + u32(513)),
    'shared': module(mem=b'\x03' + u32(1) + u32(2)),
    'memory64': module(mem=b'\x04' + u32(1)),
    # Grow to 512 pages, then check growth by one page returns -1.
    'grow': module(b'\x41\xff\x03\x40\0\x1a\x41\x01\x40\0\x41\x7f\x47\x0b',
                   mem=b'\0\x01'),
    'max-memory': module(mem=b'\x01' + u32(512) + u32(512)),
    'oob': module(b'\x41\0\x28\x02\0\x0b', mem=b'\0\0'),
    'last-byte': module(b'\x41\xff\xff\x03\x2d\0\0\x0b', mem=b'\0\x01'),
    'past-end': module(b'\x41\x80\x80\x04\x2d\0\0\x0b', mem=b'\0\x01'),
    'overflow-offset': module(b'\x41\x7f\x28\x02\xff\xff\xff\xff\x0f\x0b', mem=b'\0\x01'),
    'big-table': module(table=17000000),
    'many-tables': module(table=1, table_count=64),
    'many-globals': module(globals_=120000),
    'huge-data': module(mem=b'\0' + u32(256), segment=b'\xa5' * (8 * 1024 * 1024)),
    'section-order': b'\0asm\1\0\0\0' + b''.join(
        raw for _, raw in sorted(split_sections(module()),
                                 key=lambda item: {3: 0, 1: 1}.get(item[0], item[0]))),
    'duplicate-type': insert_after(module(), 1, section(1, b'\0')),
    'duplicate-memory': insert_after(module(mem=b'\0\x01'), 5,
                                     section(5, b'\x01\x01\x01\x02')),
    'unknown-section': module() + b'\xff\0',
    'invalid-export-kind': replace_section(
        module(), 7, b'\x01' + name('script_main') + b'\x04\0'),
    'invalid-export-index': replace_section(
        module(), 7, b'\x01' + name('script_main') + b'\0\x01'),
    'truncated-export-kind': replace_section(
        module(), 7, b'\x01' + name('script_main')),
    'truncated-export-index': replace_section(
        module(), 7, b'\x01' + name('script_main') + b'\0'),
    'memory-max-below-initial': module(mem=b'\x01\x02\x01'),
    'memory-over-cap': module(
        b'\x41\xff\x03\x40\0\x1a\x41\x01\x40\0'
        b'\x41\x7f\x47\x0b', mem=b'\x01\x01' + u32(513)),
    'bad-magic': b'badmagic',
    'garbage': bytes((i * 73 + 19) & 255 for i in range(4096)),
    'bad-section': module() + b'\1\xff\xff\xff\xff\x1f',
    'bad-opcode': module(b'\xff\x0b'),
    'duplicate-export': module(hook='script_main'),
}


def pad_module(data, target):
    start = target - len(data) - 32
    for payload in range(start, target - len(data) + 1):
        candidate = data + section(0, name('rss') + b'\xa5' * payload)
        if len(candidate) == target:
            return candidate
    raise ValueError('cannot pad module to requested size')


cases['max-module'] = pad_module(module(), 16 * 1024 * 1024)


def automatic(hook=None):
    data = b'\0asm\1\0\0\0'
    # Separate () -> i32 entry and () -> void automatic function.
    data += section(1, b'\x02\x60\0\x01\x7f\x60\0\0')
    data += section(3, b'\x02\0\x01')
    exports = name('script_main') + b'\0\0'
    if hook:
        exports += name(hook) + b'\0\x01'
    data += section(7, u32(2 if hook else 1) + exports)
    if not hook:
        data += section(8, b'\x01')
    entry = b'\0\x41\0\x0b'
    loop = b'\0\x03\x40\x0c\0\x0b\x0b'
    return data + section(10, b'\x02' + u32(len(entry)) + entry + u32(len(loop)) + loop)


cases['start'] = automatic()
for hook in ('__wasm_call_ctors', '__post_instantiate', '_initialize'):
    cases['loop-' + hook] = automatic(hook)
cases['padded-hook'] = replace_section(
    automatic('__wasm_call_ctors'), 7,
    u32(2) + name('script_main') + b'\0' + u32(0)
    + padded_name('__wasm_call_ctors') + b'\0' + u32(1))
for key, value in cases.items():
    (out / (key + '.wasm')).write_bytes(value)
(out / '.stamp').touch()
