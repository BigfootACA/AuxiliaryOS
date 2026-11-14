#!/usr/bin/env python3
import argparse
import hashlib
import json
import pathlib
import struct


def put32(data, offset, value):
    struct.pack_into('<I', data, offset, value)


def put64(data, offset, value):
    struct.pack_into('<Q', data, offset, value)


def rehash(data):
    data[32:64] = bytes(32)
    data[32:64] = hashlib.sha256(data).digest()


def make_corpus(source, destination):
    original = bytearray(pathlib.Path(source).read_bytes())
    if original[:8] != b'AUXPOL\x00\x01' or len(original) < 80 + 17 * 24:
        raise ValueError('input is not a v1 policy with all required sections')
    serial = struct.unpack_from('<Q', original, 16)[0]
    if not serial:
        raise ValueError('input must have a nonzero serial')
    candidates = [('valid', original, 0, True)]

    def add(name, mutate, previous=0, update_hash=True):
        data = original.copy()
        mutate(data)
        if update_hash:
            rehash(data)
        candidates.append((name, data, previous, False))

    add('bad-magic', lambda data: data.__setitem__(0, ord('X')))
    add('bad-version', lambda data: put32(data, 8, 2))
    add('truncated-header', lambda data: data.__delitem__(slice(20, None)), update_hash=False)
    add('truncated-section', lambda data: data.__delitem__(slice(-1, None)), update_hash=False)
    add('bad-digest', lambda data: data.__setitem__(32, data[32] ^ 1), update_hash=False)
    add('offset-outside', lambda data: put64(data, 80 + 8, len(data) + 1))
    add('offset-overflow', lambda data: put64(data, 80 + 8, 0xffffffffffffffff))
    first_offset = struct.unpack_from('<Q', original, 80 + 8)[0]
    add('overlap', lambda data: put64(data, 80 + 24 + 8, first_offset))
    add('duplicate-section', lambda data: put32(data, 80 + 24, 1))
    add('reserved-header', lambda data: put32(data, 28, 1))
    add('serial-rollback', lambda data: None, previous=serial)
    rules_offset, rules_length = struct.unpack_from('<QQ', original, 80 + 6 * 24 + 8)
    if rules_length < 32:
        raise ValueError('input must contain an access rule')
    add('bad-rule-source', lambda data: put32(data, rules_offset, 0xffffffff))
    add('bad-rule-mask', lambda data: put64(data, rules_offset + 16, 1 << 63))
    classes_offset, classes_length = struct.unpack_from('<QQ', original, 80 + 1 * 24 + 8)
    if classes_length < 16:
        raise ValueError('input must contain a class')
    add('bad-string-offset', lambda data: put32(data, classes_offset, 0xffffffff))
    member_offset, member_length = struct.unpack_from('<QQ', original, 80 + 5 * 24 + 8)
    if member_length < 4:
        raise ValueError('input must contain an attribute member')
    add('bad-attribute-member', lambda data: put32(data, member_offset, 0xffffffff))
    boolean_nodes, boolean_length = struct.unpack_from('<QQ', original, 80 + 10 * 24 + 8)
    constraint_nodes, constraint_length = struct.unpack_from('<QQ', original, 80 + 12 * 24 + 8)
    contexts_offset, contexts_length = struct.unpack_from('<QQ', original, 80 + 16 * 24 + 8)
    if boolean_length < 8 or constraint_length < 8 or contexts_length < 16:
        raise ValueError('input must contain boolean nodes, constraints, and contexts')
    add('bad-boolean-opcode', lambda data: put32(data, boolean_nodes, 999))
    add('bad-constraint-opcode', lambda data: put32(data, constraint_nodes, 999))
    add('bad-context-kind', lambda data: put32(data, contexts_offset, 999))

    def append_unknown(flags):
        data = original.copy()
        header = struct.unpack_from('<I', data, 12)[0]
        count = struct.unpack_from('<I', data, 24)[0]
        data[header:header] = bytes(24)
        put32(data, 12, header + 24)
        put32(data, 24, count + 1)
        for index in range(count):
            offset_position = 80 + index * 24 + 8
            put64(data, offset_position, struct.unpack_from('<Q', data, offset_position)[0] + 24)
        struct.pack_into('<IIQQ', data, 80 + count * 24, 1000, flags, len(data), 0)
        rehash(data)
        return data

    candidates.append(('unknown-mandatory', append_unknown(0), 0, False))
    candidates.append(('unknown-optional', append_unknown(1), 0, True))
    destination = pathlib.Path(destination)
    destination.mkdir(parents=True, exist_ok=True)
    manifest = []
    for name, data, previous, accepted in candidates:
        filename = name + '.bin'
        (destination / filename).write_bytes(data)
        manifest.append({'file': filename, 'previous_serial': previous, 'accepted': accepted})
    (destination / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    return manifest


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('policy')
    parser.add_argument('destination')
    args = parser.parse_args()
    make_corpus(args.policy, args.destination)


if __name__ == '__main__':
    main()
