#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Require production IPCBUS method publishers to declare their access policy."""

import argparse
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
IMPLICIT = re.compile(r"\bipcbus_kmethod_create(?:_ex|_mode(?:_bus)?)?\s*\(")
USER_METHOD = re.compile(r'\bipcbus_create_method(?:_ex)?\s*\(')
USER_POLICY = re.compile(r'\b(?:ipcbus_(?:set_mode|chmod)|vmmgr_private_acl)\s*\(')
# Generic caller-controlled wrapper, and a component of server.c's declared bus.
INHERITED_POLICY = {'user/libcoro/bus.c', 'user/confd/secret.c'}
# A 0600 method is deliberately callable only through CAP_IPC_OWNER, which
# bypasses the permission bits after ordinary execution permission is denied.
CAPABILITY_ONLY_MODE = 0o600


def sources(revision):
    if revision:
        result = subprocess.run(
            ["git", "grep", "-l", "-E",
             r"ipcbus_kmethod_create|ipcbus_create_method|kobject_bus_method",
             revision, "--", "kernel", "user"],
            cwd=ROOT, text=True, capture_output=True, check=False,
        )
        if result.returncode not in (0, 1):
            raise RuntimeError(result.stderr)
        paths = [path.split(":", 1)[1] for path in result.stdout.splitlines()]
    else:
        paths = (str(p.relative_to(ROOT)) for folder in ['kernel', 'user']
                 for p in (ROOT / folder).rglob('*.c'))
    for path in paths:
        if not path.endswith(".c") or path.startswith("kernel/tests/"):
            continue
        if path == "kernel/ipc/ipcbus/kapi.c":
            continue
        if '/tests/' in path or path.startswith(('user/ktest/', 'user/libc/', 'user/test-provider/')):
            continue
        if path.endswith(('/selftest.c', '-selftest.c', '/test-provider.c')):
            continue
        if revision:
            text = subprocess.check_output(
                ["git", "show", f"{revision}:{path}"], cwd=ROOT, text=True,
            )
        else:
            text = (ROOT / path).read_text()
        yield path, text


def descriptors(text):
    pattern = r'"(?:\\.|[^"\\])*"|/\*.*?\*/|//[^\n]*'
    clean = re.sub(pattern, lambda m: m[0] if m[0].startswith('"') else
                   '\n' * m[0].count('\n'), text, flags=re.S)
    arrays = re.finditer(r'\bkobject_bus_method\s+\w+\s*\[[^]]*\]\s*=\s*\{', clean)
    for array in arrays:
        depth, start = 1, None
        for token in re.finditer(r'"(?:\\.|[^"\\])*"|[{}]', clean[array.end():]):
            at = array.end() + token.start()
            if token[0] == '{':
                depth += 1
                if depth == 2:
                    start = at
            elif token[0] == '}':
                if depth == 2:
                    yield clean[start:at + 1], clean.count('\n', 0, start) + 1
                depth -= 1
                if not depth:
                    break


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--revision", help="check a committed tree instead")
    args = parser.parse_args()
    failures = []
    invalid = []
    for path, text in sources(args.revision):
        if path.startswith('user/') and USER_METHOD.search(text) and \
                not USER_POLICY.search(text) and path not in INHERITED_POLICY:
            failures.append(f'{path}: declare the userspace method policy')
        for match in IMPLICIT.finditer(text):
            line = text.count("\n", 0, match.start()) + 1
            failures.append(f"{path}:{line}: declare both mode and group")
        for entry, line in descriptors(text):
            mode = re.search(r'\.mode\s*=\s*(?:IPCBUS_(?:SYSTEM|ADMIN)_ONLY\s*\|\s*)?'
                             r'(0[0-7]*|[1-9][0-9]*)\s*[,}]', entry)
            group = re.search(r'\.group\s*=', entry)
            value = int(mode[1], 8 if mode[1].startswith('0') else 10) if mode else 0
            if not group or not mode or (not value & 0o111 and
                                         value != CAPABILITY_ONLY_MODE):
                invalid.append(f"{path}:{line}: declare an executable mode and a group")
    for failure in failures + invalid:
        print(failure)
    print(f"ipcbus method policy: {len(failures)} implicit declarations")
    print(f"ipcbus method policy: {len(invalid)} invalid descriptor declarations")
    return bool(failures or invalid)


if __name__ == "__main__":
    raise SystemExit(main())
