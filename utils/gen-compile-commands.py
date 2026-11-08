#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Turn one-space-separated compile records into a JSON compilation database."""
import os
import shlex
import sys


def encode(value):
    """Escape every JSON control character while preserving UTF-8 text."""
    out = []
    for char in value:
        code = ord(char)
        if char == '\\':
            out.append('\\\\')
        elif char == '"':
            out.append('\\"')
        elif code == 8:
            out.append('\\b')
        elif code == 9:
            out.append('\\t')
        elif code == 10:
            out.append('\\n')
        elif code == 12:
            out.append('\\f')
        elif code == 13:
            out.append('\\r')
        elif code < 32 or code == 127:
            out.append('\\u%04x' % code)
        else:
            out.append(char)
    return '"' + ''.join(out) + '"'


def main():
    directory, commands = sys.argv[1:3]
    entries = {}
    with open(commands, 'rb') as stream:
        for raw in stream:
            line = raw.decode('utf-8', 'surrogateescape').rstrip('\n')
            parts = line.split(' ', 2)
            if len(parts) != 3:
                continue
            source, output, command = parts
            entries[output] = (source, output, command)
    fields = ('arguments', 'directory', 'file', 'output')
    print('[', end='')
    first = True
    for source, output, command in entries.values():
        source_path = source if os.path.isabs(source) else os.path.join(directory, source)
        if not os.path.exists(source_path):
            continue
        if not first:
            print(',', end='')
        first = False
        values = {
            'arguments': '[' + ','.join(encode(arg) for arg in shlex.split(command)) + ']',
            'directory': encode(directory),
            'file': encode(source),
            'output': encode(output),
        }
        print('\n\t{', end='')
        for field_index, field in enumerate(fields):
            print('\n\t\t' + encode(field) + ':' + values[field], end='')
            if field_index + 1 < len(fields):
                print(',', end='')
        print('\n\t}', end='')
    print('\n]')


if __name__ == '__main__':
    main()
