#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Boot the relocating stub under QEMU using the fixed MSM8916 loader
# addresses: kernel 0x80080000, tags/DTB 0x81e00000, ramdisk 0x82000000.
# The guest needs 2 GiB of RAM so that all of them are mapped.
#
# With -e the device tree gets the simple-framebuffer and ramoops nodes that
# lk2nd adds for a Linux boot, with -R the RAM regions are saved after the
# guest exits so the console capture can be checked.

set -euo pipefail

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
OUT=""
KERNEL=""
DTB=""
INITRAMFS=""
EVIDENCE=""
DUMP=""
CMDLINE="loglevel=6 kernel_only_test poweroff_after_test"
TIMEOUT="${TIMEOUT:-300}"
QEMU="${QEMU:-qemu-system-aarch64}"
CROSS_COMPILE="${CROSS_COMPILE:-aarch64-linux-gnu-}"

while getopts "k:d:i:o:c:t:eR:" opt;do
	case "$opt" in
		k)KERNEL="$OPTARG";;
		d)DTB="$OPTARG";;
		i)INITRAMFS="$OPTARG";;
		o)OUT="$OPTARG";;
		c)CMDLINE="$OPTARG";;
		t)TIMEOUT="$OPTARG";;
		e)EVIDENCE=1;;
		R)DUMP="$OPTARG";;
		*)echo "usage: $0 -k <arm64 Image> [-d <dtb>] [-i <initramfs.cpio>] [-o outdir] [-e] [-R ram.bin]" >&2;exit 2;;
	esac
done
[ -n "$KERNEL" ]&&[ -s "$KERNEL" ]||{ echo "missing kernel image" >&2;exit 2; }
[ -n "$OUT" ]||OUT="$(mktemp -d "${TMPDIR:-/var/tmp}/msm8916-stub.XXXXXX")"
mkdir -p "$OUT"

make -C "$TOPDIR/utils/msm8916-boot-stub" O="$OUT" KERNEL="$KERNEL" \
	DTB="$DTB" CROSS_COMPILE="$CROSS_COMPILE" >"$OUT/stub-build.log" 2>&1||{
	cat "$OUT/stub-build.log";exit 1;
	}
echo "stub image: $(stat -c %s "$OUT/stub.img") bytes"

if [ -n "$DTB" ];then
	python3 - "$OUT/stub.img" "$DTB" <<'PY'
import struct,sys
image,dtb=sys.argv[1],sys.argv[2]
data=open(image,'rb').read()
offset=struct.unpack_from('<I',data,0x2c)[0]
want=open(dtb,'rb').read()
if data[offset:offset+len(want)]!=want:
	sys.exit('embedded device tree not at the recorded offset %#x'%offset)
print('embedded device tree at %#x (%d bytes)'%(offset,len(want)))
PY
fi

# QEMU entry trampoline: stand in for the stock loader and jump to the
# stub at the hardware kernel address with the device tree pointer.
cat >"$OUT/trampoline.S" <<'TRAMP'
.section .text.entry,"ax"
.global _start
_start:
	b	tramp
	.word	0
	.quad	0x80000
	.quad	tramp_end - _start
	.quad	0
	.quad	0
	.quad	0
	.quad	0
	.word	0x644d5241
	.word	0
tramp:
	mov	x0,#0x81e00000
	movz	x9,#0x8008,lsl #16
	br	x9
tramp_end:
TRAMP
"${CROSS_COMPILE}gcc" -c -o "$OUT/trampoline.o" "$OUT/trampoline.S"
"${CROSS_COMPILE}objcopy" -O binary "$OUT/trampoline.o" "$OUT/trampoline.bin"

# Device tree for the same machine, with the hardware placement recorded.
"$QEMU" -machine virt,dumpdtb="$OUT/base.dtb" -cpu cortex-a53 -smp 2 -m 2048 \
	-nographic >/dev/null 2>&1
fdtput -t s "$OUT/base.dtb" /chosen bootargs "$CMDLINE"
if [ -n "$INITRAMFS" ];then
	cpio -it <"$INITRAMFS" >/dev/null 2>&1||{ echo "invalid initramfs" >&2;exit 2; }
	start=$((0x82000000))
	end=$((start + $(stat -c %s "$INITRAMFS")))
	fdtput -t x "$OUT/base.dtb" /chosen linux,initrd-start "$(printf '0x%x' "$start")"
	fdtput -t x "$OUT/base.dtb" /chosen linux,initrd-end "$(printf '0x%x' "$end")"
fi

if [ -n "$EVIDENCE" ];then
	CMDLINE="$CMDLINE lk2nd.pass-simplefb=relocate lk2nd.pass-ramoops"
	fdtput -t s "$OUT/base.dtb" /chosen bootargs "$CMDLINE"
	python3 - "$OUT/base.dtb" <<'PY'
import re, subprocess, sys

path = sys.argv[1]
text = subprocess.run(['dtc', '-I', 'dtb', '-O', 'dts', path],
                      check=True, capture_output=True, text=True).stdout
used = [int(value, 16) for value in
        re.findall(r'phandle = <0x([0-9a-f]+)>', text)]
phandle = max(used, default=0) + 1

# The nodes lk2nd adds when the cmdline asks for them: a reserved
# cor-splash region referenced by a simple-framebuffer under /chosen,
# and the ramoops console region at the end of its scratch area.
reserved = '''
\treserved-memory {
\t\t#address-cells = <0x2>;
\t\t#size-cells = <0x2>;
\t\tranges;

\t\tcont-splash@9f600000 {
\t\t\treg = <0x0 0x9f600000 0x0 0x384000>;
\t\t\tno-map;
\t\t\tphandle = <0x%x>;
\t\t};

\t\tramoops@9ff80000 {
\t\t\tcompatible = "ramoops";
\t\t\treg = <0x0 0x9ff80000 0x0 0x80000>;
\t\t\tno-map;
\t\t\trecord-size = <0x2000>;
\t\t\tconsole-size = <0x40000>;
\t\t\tpmsg-size = <0x0>;
\t\t\tftrace-size = <0x0>;
\t\t};
\t};
''' % phandle
text = text.rstrip()
if not text.endswith('};'):
	sys.exit('unexpected device tree text')
text = text[:-2] + reserved + '};\n'

match = re.search(r'(?m)^\tchosen \{\n', text)
if not match:
	sys.exit('device tree has no /chosen node')
close = re.compile(r'(?m)^\t\};\n').search(text, match.end())
if not close:
	sys.exit('unterminated /chosen node')
props = ('\t\t#address-cells = <0x2>;\n'
         '\t\t#size-cells = <0x2>;\n'
         '\t\tranges;\n')
framebuffer = ('''
\t\tframebuffer@9f600000 {
\t\t\tcompatible = "simple-framebuffer";
\t\t\treg = <0x0 0x9f600000 0x0 0x384000>;
\t\t\tmemory-region = <0x%x>;
\t\t\twidth = <0x2d0>;
\t\t\theight = <0x500>;
\t\t\tstride = <0xb40>;
\t\t\tformat = "x8r8g8b8";
\t\t\tstatus = "okay";
\t\t};
''' % phandle)
text = (text[:match.end()] + props + text[match.end():close.start()] +
        framebuffer + text[close.start():])

subprocess.run(['dtc', '-I', 'dts', '-O', 'dtb', '-o', path, '-'],
               input=text, text=True, check=True, capture_output=True)
print('evidence device tree: simplefb at 0x9f600000, ramoops at 0x9ff80000')
PY
fi

log="$OUT/boot.log"

machine=(-machine virt)
if [ -n "$DUMP" ];then
	RAMFILE="$OUT/ram.bin"
	machine=(-machine virt,memory-backend=mem
		-object "memory-backend-file,id=mem,size=2048M,mem-path=$RAMFILE,share=on")
fi
run=("$QEMU" "${machine[@]}" -cpu cortex-a53 -smp 2 -m 2048 -display none
	-no-reboot -kernel "$OUT/trampoline.bin" -serial "file:$log"
	-device "loader,file=$OUT/stub.img,addr=0x80080000,force-raw=on"
	-device "loader,file=$OUT/base.dtb,addr=0x81e00000,force-raw=on")
[ -z "$INITRAMFS" ]||run+=(-device "loader,file=$INITRAMFS,addr=0x82000000,force-raw=on")

set +e
timeout "$TIMEOUT" "${run[@]}" >/dev/null 2>&1
rc=$?
set -e

ok=0
if grep -aq 'powering off' "$log";then
	echo "PASS: kernel booted from 0xa0000000 with the stub image"
	ok=1
fi

if [ -n "$DUMP" ];then
	python3 - "$RAMFILE" "$DUMP" "$OUT/fb.ppm" <<'PY'
import struct, sys

ramfile, dump, ppm = sys.argv[1:4]
RAM_BASE = 0x40000000
RAMOOPS = 0x9ff80000
RAMOOPS_SIZE = 0x80000
CONSOLE_OFF = 0x40000
FB = 0x9f600000
FB_WIDTH, FB_HEIGHT = 720, 1280

ram = open(ramfile, 'rb')
def region(address, size):
	ram.seek(address - RAM_BASE)
	return ram.read(size)

oops = region(RAMOOPS, RAMOOPS_SIZE)
open(dump, 'wb').write(oops)

console = oops[CONSOLE_OFF:]
signature, start, size = struct.unpack_from('<III', console)
if signature != 0x43474244:
	sys.exit('ramoops console signature 0x%08x, expected 0x43474244' % signature)
data = console[12:]
if size > len(data) or start > len(data) or not size:
	sys.exit('ramoops console state start %#x size %#x is invalid' %
	         (start, size))
if start >= size:
	text = data[start - size:start]
else:
	text = data[len(data) - (size - start):] + data[:start]
open(dump + '.txt', 'wb').write(text)
for marker in (b'RAM Oops console', b'vconsole initialized'):
	if marker not in text:
		sys.exit('ramoops console does not contain %r' % marker)
print('ramoops console: %d bytes, %d used, markers found' %
      (len(data), size))

framebuffer = region(FB, FB_WIDTH * FB_HEIGHT * 4)
open(ppm, 'wb').write(b'P6\n%d %d\n255\n' %
                      (FB_WIDTH, FB_HEIGHT))
with open(ppm, 'ab') as out:
	for i in range(0, len(framebuffer), 4):
		blue, green, red = framebuffer[i:i + 3]
		out.write(bytes((red, green, blue)))
lit = sum(1 for byte in framebuffer if byte)
if lit < 1000:
	sys.exit('framebuffer has only %d non-zero bytes' % lit)
print('framebuffer: %d non-zero bytes, %s written' % (lit, ppm))
PY
fi

if [ "$ok" = 1 ];then
	exit 0
fi
echo "FAIL: no poweroff marker (rc=$rc); log tail:" >&2
tail -40 "$log" >&2
exit 1
