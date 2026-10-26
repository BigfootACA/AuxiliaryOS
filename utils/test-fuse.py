#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Run an unmodified upstream example and a real virtio-fs backend."""
import hashlib
import os
from pathlib import Path
import re
import select
import signal
import shutil
import subprocess
import tempfile
import time
import urllib.request

ROOT = Path(__file__).resolve().parent.parent
OUTPUT = Path(os.environ.get('O', ROOT / 'build-codex')).resolve()


def compile_example(directory):
    source = OUTPUT / 'upstream-hello.c'
    if not source.exists():
        source.write_bytes(urllib.request.urlopen(
            'https://raw.githubusercontent.com/libfuse/libfuse/fuse-3.16.2/example/hello.c',
            timeout=30).read())
    (directory / 'upstream.sha256').write_text(hashlib.sha256(source.read_bytes()).hexdigest() + '\n')
    obj, elf = directory / 'upstream.o', directory / 'upstream-hello'
    subprocess.run(['aarch64-linux-gnu-gcc', '-DUSER', '-std=gnu23', '-Wall', '-Wextra',
                    '-Werror', '-Wno-sign-compare', '-ffreestanding', '-fPIC', '-fshort-wchar',
                    f'-I{OUTPUT}/include', f'-I{ROOT}/include', f'-I{ROOT}/include/stdc',
                    f'-I{ROOT}/include/arch', f'-I{ROOT}/include/arch/arm64', '-c', str(source),
                    '-o', str(obj)], check=True)
    subprocess.run(['aarch64-linux-gnu-g++', '-nostdlib', '-nostartfiles', '-pie',
                    '-Wl,--no-undefined', '-Wl,--hash-style=sysv', '-Wl,-dynamic-linker,/lib/ld.so',
                    '-Wl,-e,user_crt_start', f'-Wl,-rpath-link,{OUTPUT}/user',
                    str(OUTPUT / 'user/start.c.o'), str(obj), f'-L{OUTPUT}/user',
                    '-lfuse3', '-lc', '-o', str(elf)], check=True)
    archive = directory / 'archive'
    shutil.copytree(OUTPUT / 'test-initramfs.dir', archive)
    shutil.copy2(elf, archive / 'usr/bin/upstream-hello')
    image = directory / 'initramfs.cpio'
    with image.open('wb') as target:
        files = subprocess.run(['find', '.', '-mindepth', '1', '-print0'], cwd=archive,
                               check=True, stdout=subprocess.PIPE).stdout
        subprocess.run(['cpio', '--null', '-o', '--quiet', '-H', 'newc'], cwd=archive,
                       input=files, stdout=target, check=True)
    return image


def main():
    directory = Path(tempfile.mkdtemp(prefix='fuse-extra-', dir=OUTPUT))
    print(f'logs: {directory}', flush=True)
    temp = directory / 'tmp'
    temp.mkdir()
    os.environ['TMPDIR'] = str(temp)
    image = compile_example(directory)
    shared = directory / 'shared'
    shared.mkdir()
    (shared / 'seed').write_text('FUSE_VIRTIO_SEED\n')
    sock = directory / 'vhost.sock'
    backend = guest = None
    try:
        sync_trace = directory / 'virtiofsd-sync.log'
        backend = subprocess.Popen(['strace', '-f', '-qq', '-y', '-o', str(sync_trace),
                                    '-e', 'trace=fsync,fdatasync',
                                    '/usr/lib/virtiofsd', '--shared-dir', str(shared),
                                    '--socket-path', str(sock), '--sandbox', 'none',
                                    '--translate-uid', f'guest:0:{os.getuid()}:1',
                                    '--translate-gid', f'guest:0:{os.getgid()}:1'],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                                   start_new_session=True)
        with (directory / 'virtiofsd.log').open('wb') as log:
            data = bytearray()
            end = time.monotonic() + 20
            while b'Waiting for vhost-user' not in data:
                if backend.poll() is not None or time.monotonic() >= end:
                    raise RuntimeError('virtiofsd did not publish socket readiness')
                if select.select([backend.stderr], [], [], .2)[0]:
                    chunk = os.read(backend.stderr.fileno(), 65536)
                    data.extend(chunk)
                    log.write(chunk)
                    log.flush()
        accelerator = subprocess.check_output([str(ROOT / 'utils/qemu-accel.sh')], text=True).strip()
        cpu = 'host' if accelerator == 'kvm' else 'cortex-a710'
        command = ['qemu-system-aarch64', '-machine', 'virt,virtualization=off,memory-backend=ram',
                   '-accel', accelerator, '-cpu', cpu, '-smp', '2', '-m', '512M',
                   '-object', f'memory-backend-file,id=ram,size=512M,mem-path={directory}/guest.ram,share=on',
                   '-device', 'virtio-rng-pci', '-chardev', f'socket,id=vfs,path={sock}',
                   '-device', 'vhost-user-fs-pci,chardev=vfs,tag=fuse-test',
                   '-display', 'none', '-monitor', 'none', '-no-reboot',
                   '-kernel', str(OUTPUT / 'kernel.kern'), '-initrd', str(image),
                   '-append', 'loglevel=6 rdinit=/bin/sh', '-serial', 'stdio']
        with (directory / 'guest.log').open('wb') as log, (directory / 'qemu.log').open('wb') as error:
            guest = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=error)
            data = bytearray()

            def receive(marker, timeout=60):
                end = time.monotonic() + timeout
                while marker not in data:
                    if guest.poll() is not None or time.monotonic() >= end:
                        raise RuntimeError(f'guest did not reach {marker!r}')
                    if select.select([guest.stdout], [], [], .2)[0]:
                        chunk = os.read(guest.stdout.fileno(), 65536)
                        data.extend(chunk)
                        log.write(chunk)
                        log.flush()
                        if b'PANIC' in data or b'Unhandled CPU Exception' in data:
                            raise RuntimeError('guest kernel fault')

            def send(text):
                guest.stdin.write(text.encode() + b'\n')
                guest.stdin.flush()

            receive(b'# ')
            send('mkdir -p /tmp/fuse-ext; /usr/bin/upstream-hello -f -s '
                 '-oro,attr_timeout=0,kernel_cache /tmp/fuse-ext & external_pid=$!')
            receive(b'(fuse) on /tmp/fuse-ext')
            send("cat /tmp/fuse-ext/hello; printf 'EXT_READ_%s\\n' DONE")
            receive(b'EXT_READ_DONE')
            if b'Hello World!\r\n' not in data and b'Hello World!\n' not in data:
                raise RuntimeError('unmodified upstream hello returned the wrong content')
            start = len(data)
            send("printf x > /tmp/fuse-ext/hello; printf 'EXT_WRITE_RC_%s\\n' $?; "
                 "printf 'RO_CHECK_%s\\n' DONE")
            receive(b'RO_CHECK_DONE')
            if (b'Read-only file system' not in data[start:]
                    or not re.search(rb'EXT_WRITE_RC_[1-9][0-9]*', data[start:])):
                raise RuntimeError('ro did not reach the kernel mount flags')
            send("umount /tmp/fuse-ext; wait $external_pid; printf 'EXT_EXIT_%s\\n' $?")
            receive(b'EXT_EXIT_0')
            send('mkdir -p /tmp/fuse-virtio; mount -t virtio-fs fuse-test /tmp/fuse-virtio')
            receive(b'(virtio-fs) on /tmp/fuse-virtio')
            send('/usr/bin/fuse-api-test /tmp/fuse-virtio')
            receive(b'FUSE_DIRECTORY_OK')
            trace = sync_trace.read_text()
            if len(re.findall(r'fsync\([^\n]* = 0', trace)) != 2:
                raise RuntimeError('root directory sync did not reach both actual virtiofsd handles')
            steps = ["grep -Fx FUSE_VIRTIO_SEED /tmp/fuse-virtio/seed",
                     "printf 'virtio changed\\n' > /tmp/fuse-virtio/created",
                     "mkdir /tmp/fuse-virtio/sub",
                     "mv /tmp/fuse-virtio/created /tmp/fuse-virtio/sub/moved",
                     "grep -Fx 'virtio changed' /tmp/fuse-virtio/sub/moved",
                     "rm /tmp/fuse-virtio/sub/moved",
                     "rmdir /tmp/fuse-virtio/sub", "umount /tmp/fuse-virtio"]
            for index, step in enumerate(steps):
                send(step + f" && printf 'VIRTIO_{index}_%s\\n' OK")
                receive(f'VIRTIO_{index}_OK'.encode())
            send('poweroff -f')
            guest.wait(timeout=30)
            if guest.returncode:
                raise RuntimeError(f'qemu exited with {guest.returncode}')
        print('FUSE upstream hello, real virtio-fs operations and two backend directory fsyncs passed', flush=True)
    finally:
        for process in (guest, backend):
            if process is backend and process is not None:
                try:
                    os.killpg(process.pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
            if process is not None and process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
        (directory / 'guest.ram').unlink(missing_ok=True)
        shutil.rmtree(directory / 'archive', ignore_errors=True)
        shutil.rmtree(temp, ignore_errors=True)


if __name__ == '__main__':
    main()
