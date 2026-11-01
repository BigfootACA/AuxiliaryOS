#!/bin/bash
set -euo pipefail

BUILD_DIR="${O:-$(cd "$(dirname "$0")/.." && pwd)}"
QEMU="${QEMU:-qemu-system-aarch64}"
KERNEL_IMAGE="${SPARSE_PAGE_KERNEL:-$BUILD_DIR/kernel.kern}"
TEST_INITRD="${SPARSE_PAGE_INITRD:-$BUILD_DIR/test-initramfs.cpio}"
OUT="$BUILD_DIR/sparse-page-metadata-test"
DTB="$OUT/sparse-memory.dtb"
LOG="$OUT/serial.log"
PAGE_SIZE=4096
CHUNK_SIZE=$((192*1024*1024))
STRIDE=$((256*1024*1024))

fail(){ echo "FAIL: $*" >&2;exit 1; }
need(){ command -v "$1" >/dev/null 2>&1||fail "missing tool: $1"; }

need "$QEMU"
need dtc
need fdtget
need fdtput
[ -s "$KERNEL_IMAGE" ]||fail "missing kernel image: $KERNEL_IMAGE"
[ -s "$TEST_INITRD" ]||fail "missing test initramfs: $TEST_INITRD"
mkdir -p "$OUT"

"$QEMU" -machine "virt,virtualization=off,dumpdtb=$OUT/qemu.dtb" \
	-accel kvm -cpu host -smp 4 -m 4G -display none -no-reboot
dtc -I dtb -O dts -o "$OUT/qemu.dts" "$OUT/qemu.dtb"
dtc -I dts -O dtb -p 65536 -o "$DTB" "$OUT/qemu.dts"

region_count=0
total_bytes=0
hole_bytes=0
found_memory=0
append_hole(){
	local start="$1" length="$2" address node
	printf -v address '%x' "$start"
	printf -v base_hi '%x' "$((start>>32))"
	printf -v base_lo '%x' "$((start&0xffffffff))"
	printf -v size_hi '%x' "$((length>>32))"
	printf -v size_lo '%x' "$((length&0xffffffff))"
	node="/reserved-memory/hole@$address"
	fdtput -c "$DTB" "$node"
	fdtput -t x "$DTB" "$node" reg "$base_hi" "$base_lo" "$size_hi" "$size_lo"
	hole_bytes=$((hole_bytes+length))
}
if ! fdtget -l "$DTB" /reserved-memory >/dev/null 2>&1;then
	fdtput -c "$DTB" /reserved-memory
fi
fdtput -t x "$DTB" /reserved-memory '#address-cells' 2
fdtput -t x "$DTB" /reserved-memory '#size-cells' 2
while IFS= read -r child;do
	node="/$child"
	type=$(fdtget -t s "$DTB" "$node" device_type 2>/dev/null||true)
	[ "$type" = memory ]||continue
	found_memory=1
	read -r -a cells <<<"$(fdtget -t x "$DTB" "$node" reg)"
	[ "${#cells[@]}" -gt 0 ]&&[ $((${#cells[@]}%4)) -eq 0 ]||fail "invalid memory reg at $node"
		for((i=0;i<${#cells[@]};i+=4));do
			base=$(((16#${cells[i]}<<32)|16#${cells[i+1]}))
			size=$(((16#${cells[i+2]}<<32)|16#${cells[i+3]}))
			end=$((base+size))
			cursor=$base
			total_bytes=$((total_bytes+size))
			while((cursor<end));do
				remaining=$((end-cursor))
				step=$((remaining<STRIDE?remaining:STRIDE))
				chunk=$((step<CHUNK_SIZE?step:CHUNK_SIZE))
				if((chunk>=PAGE_SIZE));then region_count=$((region_count+1));fi
				if((step>chunk));then append_hole "$((cursor+chunk))" "$((step-chunk))";fi
				cursor=$((cursor+step))
			done
		done
	done < <(fdtget -l "$DTB" /)

[ "$found_memory" = 1 ]||fail "QEMU DTB has no memory nodes"
present_bytes=$((total_bytes-hole_bytes))
((region_count>=16))||fail "fixture has only $region_count RAM regions"
((total_bytes<=4*1024*1024*1024))||fail "fixture exposes more than 4 GiB: $total_bytes bytes"
((hole_bytes>=512*1024*1024))||fail "fixture has too few physical holes: $hole_bytes bytes"
((present_bytes>=2*1024*1024*1024))||fail "fixture exposes too little available RAM: $present_bytes bytes"

args="console=ttyAMA0,115200 loglevel=6 mm_selftest driver_selftest=mm-pfn-span kernel_only_test poweroff_after_test usb_gadget_functions=adb"
gadget_count=$(tr ' ' '\n'<<<"$args"|awk '/^usb_gadget_functions=/{n++;if($0!="usb_gadget_functions=adb")bad=1}END{print n==1&&!bad?1:0}')
[ "$gadget_count" = 1 ]||fail "fixture command line is not ADB-only"

timeout 600 "$QEMU" -machine virt,virtualization=off -accel kvm -cpu host \
	-smp 4 -m 4G -display none -no-reboot -device virtio-rng-pci \
	-dtb "$DTB" -kernel "$KERNEL_IMAGE" -initrd "$TEST_INITRD" \
	-append "$args" -serial "file:$LOG"

line=$(grep -a 'page metadata covers pfn' "$LOG"|head -1||true)
[ -n "$line" ]||fail "kernel did not report boot metadata; see $LOG"
metadata_bytes=$(sed -n 's/^.*(\([0-9][0-9]*\) bytes, saved.*/\1/p'<<<"$line")
saved_hex=$(sed -n 's/^.*saved \([[:xdigit:]]\+\) bytes.*/\1/p'<<<"$line")
[ -n "$metadata_bytes" ]&&[ -n "$saved_hex" ]||fail "cannot parse metadata accounting: $line"
saved_bytes=$((16#$saved_hex))
running_gadget_count=$(sed -n 's/^.*Command line: //p' "$LOG"|
	tr -d '\r'|tr ' ' '\n'|awk '/^usb_gadget_functions=/{n++;if($0!="usb_gadget_functions=adb")bad=1}END{print n==1&&!bad?1:0}')
[ "$running_gadget_count" = 1 ]||fail "running command line is not ADB-only; see $LOG"
((metadata_bytes<=512*1024*1024))||fail "4 GiB integration map unexpectedly exceeds 512 MiB: $metadata_bytes bytes"
((saved_bytes>=16*1024*1024))||fail "guest did not retain the DT memory holes: $line"
grep -aqE 'PFN metadata span self test done: [0-9]+ passed, 0 failed' "$LOG"||
	fail "PFN span selftest failed or did not run; see $LOG"
grep -aq 'Powering off' "$LOG"||fail "test boot did not power off; see $LOG"
if grep -aqE 'PANIC|Unhandled CPU Exception|FAIL:' "$LOG";then
	fail "kernel reported a failure; see $LOG"
fi

echo "PASS: 4 GiB QEMU map reserves $hole_bytes bytes in $region_count holes, $present_bytes bytes remain available"
echo "PASS: $metadata_bytes metadata bytes, saved $saved_bytes bytes; serial log $LOG"
