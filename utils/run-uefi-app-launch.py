#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise the CLI image launch result and error paths in one QEMU boot."""
import argparse, os, select, subprocess, sys, tempfile, shutil
from pathlib import Path
from qemu_env import capture_guest_cpu, default_guest_cpu

TOP=Path(__file__).resolve().parent.parent
REQUESTED_CPU = capture_guest_cpu()

class Failure(RuntimeError): pass

class Console:
    def __init__(self, process, log):
        self.process,self.log,self.pending=process,log,bytearray()
        self.full=bytearray()
    def receive(self, marker, timeout=180):
        needle=marker.encode(); deadline=__import__('time').monotonic()+timeout
        while needle not in self.pending:
            if self.process.poll() is not None:
                data=self.process.stdout.read()
                if data:self._add(data)
                if needle not in self.pending:raise Failure(f"QEMU exited before {marker!r}")
            if needle in self.pending:break
            remaining=deadline-__import__('time').monotonic()
            if remaining<=0:raise Failure(f"timeout waiting for {marker!r}")
            if not select.select([self.process.stdout],[],[],min(remaining,1))[0]:continue
            data=os.read(self.process.stdout.fileno(),65536)
            if not data:continue
            self._add(data)
        self.pending=self.pending[self.pending.index(needle)+len(needle):]
        if b"PANIC:" in self.full or b"Unhandled CPU Exception" in self.full:
            raise Failure("guest reported a panic")
    def send(self,text):
        self.process.stdin.write(text.encode()+b"\n");self.process.stdin.flush()
    def _add(self,data):
        self.log.write(data);self.full.extend(data);self.pending.extend(data)

def run_case(build,output,case,fixture,expect):
    with tempfile.TemporaryDirectory(prefix=f"{case}.",dir=output) as directory:
        root=Path(directory)/"root"; root.mkdir()
        with (root/"initramfs.cpio").open("wb") as archive:
            subprocess.run(["cpio","-idmu","--quiet"],cwd=root,
                stdin=(build/"test-initramfs.cpio").open("rb"),stdout=subprocess.DEVNULL,check=True)
        (root/"efi").mkdir(exist_ok=True)
        if case=="not-pe":
            (root/"efi"/fixture).write_bytes(b"not a PE image")
        elif case=="wrong-arch":
            data=bytearray((build/"utils/efi-fixtures/args.efi").read_bytes())
            offset=int.from_bytes(data[60:64],"little")
            data[offset+4:offset+6]=b"\x64\x86"
            (root/"efi"/fixture).write_bytes(data)
        else:
            source=build/"shell.efi" if case=="shell" else build/f"utils/efi-fixtures/{fixture}"
            shutil.copy2(source,root/"efi"/fixture)
        payload=Path(directory)/"initramfs.cpio"
        with payload.open("wb") as output_file:
            listing=subprocess.Popen(["find",".","-mindepth","1","-print0"],cwd=root,stdout=subprocess.PIPE)
            subprocess.run(["cpio","--null","-o","--quiet","--format=newc"],cwd=root,
                stdin=listing.stdout,stdout=output_file,check=True)
            listing.stdout.close();listing.wait()
        accelerator=os.environ.get("QEMU_ACCEL","tcg")
        command_line="loglevel=6 usb_gadget_functions=adb "
        command_line+="rdinit=/bin/uefi-shell-selftest poweroff_after_test" if case=="shell" else "rdinit=/bin/sh"
        args=[os.environ.get("QEMU","qemu-system-aarch64"),"-machine",os.environ.get("QEMU_MACHINE","virt,virtualization=off"),
              "-accel",accelerator,"-cpu",default_guest_cpu(accelerator, REQUESTED_CPU),"-display","none","-no-reboot",
              "-device","virtio-rng-pci","-smp","1","-m","512","-kernel",str(build/"kernel.kern"),
              "-initrd",str(payload),"-append",command_line,
              "-serial","stdio"]
        log=output/f"{case}.log"
        with log.open("wb",buffering=0) as stream:
            process=subprocess.Popen(args,stdin=subprocess.PIPE,stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,bufsize=0)
            console=Console(process,stream)
            try:
                if case=="shell":
                    console.receive(expect,timeout=1200)
                    console.receive("Powering off")
                else:
                    console.receive("init: starting /bin/sh")
                    console.receive("# ")
                    console.send(f"/usr/bin/uefi-dxe-load --load /efi/{fixture}")
                    console.receive(expect)
                    console.receive("# ")
                    console.send("echo UEFI-APP-RETURN:$?")
                    console.receive("UEFI-APP-RETURN:1")
                process.terminate()
                try: process.wait(timeout=3)
                except subprocess.TimeoutExpired: process.kill();process.wait(timeout=10)
            finally:
                if process.poll() is None: process.kill();process.wait(timeout=10)
                process.stdin.close();process.stdout.close()
        return log

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--build",type=Path,default=Path(os.environ.get("O","build-agent2")))
    parser.add_argument("--output",type=Path,required=True)
    args=parser.parse_args();args.output.mkdir(parents=True,exist_ok=True)
    for name in ("kernel.kern","test-initramfs.cpio"):
        if not (args.build/name).is_file():raise Failure(f"missing {name}")
    try:
        run_case(args.build,args.output,"app-result","uefi-app-result.efi","EFI_STATUS=ABORTED (0x8000000000000015), exit code 1, ExitData=UEFI-APP-EXIT")
        run_case(args.build,args.output,"app-error","uefi-app-error.efi","EFI_STATUS=OUT_OF_RESOURCES")
        run_case(args.build,args.output,"not-pe","not-pe.efi","Not a PE/COFF EFI image")
        run_case(args.build,args.output,"wrong-arch","wrong.efi","EFI image architecture does not match this platform")
        run_case(args.build,args.output,"shell","Shell.efi","PASS: UEFI Shell terminal input, output and return")
        print("PASS: UEFI app launch result, errors and Shell terminal paths")
    except (Failure,OSError,subprocess.SubprocessError) as error:
        print(f"FAIL: {error}",file=sys.stderr);return 1
    return 0
if __name__=="__main__":sys.exit(main())
