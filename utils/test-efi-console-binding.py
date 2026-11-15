#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
import os
from pathlib import Path
import subprocess
import tempfile

root=Path(__file__).resolve().parent.parent
source=(root/'kernel/uefi/providers/console/input.c').read_text()
start=source.index('int efi_console_bind_input(')
end=source.index('\nbool efi_console_input_ready(',start)
body=source[start:end]
legacy='efi_console_bind_input(efi_domain*domain)' in body
if not legacy:body=body[:body.index('\nefi_console_device*efi_console_select_input(')]
with tempfile.TemporaryDirectory(prefix='efi-input-',dir=os.environ['O']) as directory:
    directory=Path(directory)
    include=directory/'binding.inc'
    include.write_text(body)
    binary=directory/'selftest'
    subprocess.run([os.environ.get('HOSTCC','gcc'),'-std=gnu11','-O2','-Wall','-Wextra','-Werror',
        f'-DEFI_CONSOLE_BINDING_SOURCE="{include}"',f'-DLEGACY_BINDING={int(legacy)}',
        str(root/'utils/test-efi-console-binding.c'),'-o',str(binary)],check=True)
    failures=0
    for case in ('reuse','null','parallel','rollback','quiesce'):
        result=subprocess.run([str(binary),case])
        failures+=result.returncode!=0
    if failures:raise SystemExit(f'{failures} production ConIn binding cases failed')
print('PASS: production ConIn binding lifecycle, device filtering and isolation, 5 cases')
