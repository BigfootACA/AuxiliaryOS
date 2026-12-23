#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Run under aux-slot on an arm64 KVM host, with O pointing to a built kernel.
set -euo pipefail
top=$(cd -- "$(dirname -- "$0")/.." && pwd)
: "${O:?set O to the session build directory}"
O=$(realpath "$O")
export O
export LC_ALL=C.UTF-8
run=$(mktemp -d "$O/wimlib-tests.XXXXXX")
mountpoint=$run/mount
mkdir "$mountpoint" "$run/data" "$run/initrd"
sudo_cmd=()
if (( EUID != 0 )); then sudo_cmd=(sudo -n); fi
loop=
source_loop=
mounted=0
source_mounted=0
cleanup() {
	if (( mounted )); then "${sudo_cmd[@]}" umount "$mountpoint"; fi
	if (( source_mounted )); then "${sudo_cmd[@]}" umount "$run/host-source"; fi
	if [[ $source_loop ]]; then "${sudo_cmd[@]}" losetup -d "$source_loop"; fi
	if [[ $loop ]]; then "${sudo_cmd[@]}" losetup -d "$loop"; fi
	if ! mountpoint -q "$mountpoint"; then
		rm -rf -- "$run/data" "$run/initrd"
		rm -f -- "$run"/*.img "$run"/*.wim "$run"/*.ntfs "$run/initrd.cpio"
	fi
}
trap cleanup EXIT
echo "WIM test logs: $run"

wim=${HOST_WIMLIB:-wimlib-imagex}
fixture=${WIMLIB_BINARY:-$O/wimlib-fixture/wimlib-imagex}
images=${WIMLIB_BOOT_IMAGES:-$O}
metadata=$top/utils/fixtures/wimlib-ntfs.py
qemu=${QEMU:-qemu-system-aarch64}
accel=${QEMU_ACCEL:-$("$top/utils/qemu-accel.sh" "$qemu")}
cpu=${QEMU_CPU:-cortex-a710}
if [[ $accel == kvm ]]; then cpu=${QEMU_CPU:-host}; fi
target=/dev/disk/by-partlabel/WIM-TARGET
offset=2048
: "${WIMLIB_CC:=aarch64-linux-gnu-gcc}"
if [[ ! -x $fixture ]]; then
	echo "no $fixture: run utils/build-wimlib-fixture.sh with O set, or set WIMLIB_BINARY" >&2
	exit 1
fi
"$WIMLIB_CC" -Wall -Wextra -Werror -O2 -static "$top/utils/fixtures/wimlib-init.c" \
	-o "$run/initrd/wim-init"
cp "$fixture" "$run/initrd/wimlib-imagex"
mkdir "$run/initrd/wim-data"

ntfs_mount() {
	"${sudo_cmd[@]}" ntfs-3g -o "streams_interface=xattr,permissions,special_files=wsl,$2" "$1" "$mountpoint"
	mounted=1
}
ntfs_unmount() {
	"${sudo_cmd[@]}" umount "$mountpoint"
	mounted=0
}
new_ntfs() {
	rm -f -- "$1"
	truncate -s "$2" "$1"
	mkntfs -F -Q "$1"
}
gpt_disk() {
	local sectors
	sectors=$(( $(stat -c %s "$2") / 512 ))
	rm -f -- "$1"
	truncate -s "$(( (sectors + 2 * offset) * 512 ))" "$1"
	printf 'label: gpt\nstart=%s, size=%s, type=%s, name="%s"\n' "$offset" "$sectors" "$3" "$4" |
		sfdisk --no-reread --no-tell-kernel "$1" >/dev/null
	dd if="$2" of="$1" bs=1M seek=1 conv=sparse,notrunc status=none
}
data_disk() {
	local mib=$1
	rm -f -- "$run/data-fs.img"
	truncate -s "${mib}M" "$run/data-fs.img"
	mkfs.ext4 -q -F -b 4096 -O '^dir_index,^metadata_csum,^metadata_csum_seed,^orphan_file,^dir_nlink' \
		-d "$run/data" "$run/data-fs.img"
	gpt_disk "$run/data.img" "$run/data-fs.img" linux WIM-DATA
	rm "$run/data-fs.img"
}
read_partition() {
	rm -f -- "$2"
	dd if="$1" of="$2" bs=1M skip=1 count="$3" conv=sparse status=none
}
guest() {
	local name=$1
	shift
	local model=${QEMU_MACHINE:-virt,virtualization=off}
	# shellcheck disable=SC2054
	local machine=( -machine "$model" -accel "$accel" -cpu "$cpu"
		-smp 2 -m 512M -display none -monitor none -nic none -no-reboot
		-drive "if=none,id=target,file=$run/target.img,format=raw"
		-device virtio-blk-pci,drive=target
		-drive "if=none,id=data,file=$run/data.img,format=raw"
		-device virtio-blk-pci,drive=data )
	if [[ $name == capture ]]; then
		# shellcheck disable=SC2054
		machine+=( -drive "if=none,id=output,file=$run/output.img,format=raw"
			-device virtio-blk-pci,drive=output )
	fi
	local rdinit=/wim-init
	if [[ $name == raw-batch ]]; then rdinit=/wim-raw-io; fi
	local trace=()
	if [[ $name == raw-batch || $name == benchmark* && ${WIMLIB_TRACE:-0} == 1 ]]; then
		printf '%s\n' virtio_blk_handle_read virtio_blk_handle_write >"$run/block-events"
		trace=(-trace "events=$run/block-events,file=$run/$name.virtio.log")
	fi
	printf '%s\n' "$@" >"$run/initrd/wim-command"
	(cd "$run/initrd" && find . -print0 | cpio -o -0 -H newc --quiet) >"$run/extra.img"
	cat "$images/initramfs.cpio" "$run/extra.img" >"$run/initrd.cpio"
	"$qemu" "${machine[@]}" -machine "dumpdtb=$run/guest.dtb" >"$run/$name.qemu.log" 2>&1
	dtc -q -I dtb -O dtb -o "$run/guest.dtb" "$run/guest.dtb"
	local TIMEFORMAT='wall=%R user=%U system=%S cpu=%P%%'
	{ time timeout "${WIMLIB_TIMEOUT:-600}" "$qemu" "${machine[@]}" "${trace[@]}" -dtb "$run/guest.dtb" \
		-kernel "$images/kernel.kern" -initrd "$run/initrd.cpio" -serial "file:$run/$name.serial.log" \
		-append "loglevel=6 rdinit=$rdinit poweroff_after_test usb_gadget_functions=adb" \
		>>"$run/$name.qemu.log" 2>&1; } 2>"$run/$name.qemu.time"
	tr -d '\r' <"$run/$name.serial.log" | grep '^WIMLIB_RESULT status=0 '
}
check_ntfs() {
	local name=$1 input=$2
	ntfsfix -n "$input" >"$run/$name.ntfsfix.log" 2>&1
	ntfs_mount "$input" ro
	"${sudo_cmd[@]}" python3 "$metadata" manifest "$mountpoint" >"$run/$name.json"
	ntfs_unmount
	diff -u "$run/source.json" "$run/$name.json"
}

benchmark_guest() {
	local label=$1 images=$2
	guest "$label" apply /wim-data/bench.wim 1 "$target"
	read_partition "$run/target.img" "$run/applied.ntfs" 1280
	ntfsfix -n "$run/applied.ntfs" >"$run/$label.ntfsfix.log" 2>&1
	ntfs_mount "$run/applied.ntfs" ro
	"${sudo_cmd[@]}" sha256sum "$mountpoint/payload.bin" | cut -d' ' -f1 | diff - "$run/benchmark.sha256"
	ntfs_unmount
	printf 'QEMU %s: ' "$label"
	cat "$run/$label.qemu.time"
}

new_ntfs "$run/source.ntfs" 64M >"$run/mkntfs.log" 2>&1
ntfs_mount "$run/source.ntfs" rw
"${sudo_cmd[@]}" python3 "$metadata" create "$mountpoint"
ntfs_unmount
ntfs_mount "$run/source.ntfs" ro
"${sudo_cmd[@]}" python3 "$metadata" manifest "$mountpoint" >"$run/source.json"
ntfs_unmount
new_ntfs "$run/blank.ntfs" 64M >>"$run/mkntfs.log" 2>&1

for compression in xpress lzx lzms; do
	"$wim" capture "$run/source.ntfs" "$run/data/$compression.wim" --compress="$compression" --norpfix --check \
		>"$run/make-$compression.log" 2>&1
	"$wim" verify "$run/data/$compression.wim" >"$run/verify-$compression.log" 2>&1
done
"$wim" capture "$run/source.ntfs" "$run/data/solid.esd" --solid --compress=LZMS --norpfix --check \
	>"$run/make-esd.log" 2>&1
"$wim" verify "$run/data/solid.esd" >"$run/verify-esd.log" 2>&1
"$wim" split "$run/data/lzx.wim" "$run/data/split.swm" 2 --check >"$run/make-swm.log" 2>&1
test -s "$run/data/split2.swm"
"$wim" verify "$run/data/split.swm" "--ref=$run/data/split*.swm" >"$run/verify-swm.log" 2>&1
data_disk 96

if (( $# == 0 )); then set -- info xpress lzx lzms esd swm capture benchmark; fi
for name; do
	case $name in
		raw-batch)
			"$WIMLIB_CC" -Wall -Wextra -Werror -O2 -static \
				"$top/utils/fixtures/wimlib-raw-io.c" -o "$run/initrd/wim-raw-io"
			gpt_disk "$run/target.img" "$run/blank.ntfs" microsoft-basic-data WIM-TARGET
			guest raw-batch
			python3 - "$run/target.img" <<'PY'
import sys

size = 256 * 1024
with open(sys.argv[1], 'rb') as disk:
    disk.seek(2 * 1024 * 1024)  # GPT partition start + guest write offset
    actual = disk.read(size)
expected = bytes((i ^ (i >> 8) ^ (i >> 16)) & 255 for i in range(size))
if actual != expected:
    raise SystemExit('raw 256 KiB host readback differs')
print('Host readback matched all 262144 bytes')
PY
			# The 256 KiB call is split by positioned_io into four 64 KiB BIOs.
			test "$(grep -c 'virtio_blk_handle_write .* nsectors 128$' "$run/raw-batch.virtio.log")" = 4
			echo 'Guest submitted four 64 KiB writes'
			;;
		info)
			gpt_disk "$run/target.img" "$run/blank.ntfs" microsoft-basic-data WIM-TARGET
			guest info info /wim-data/lzx.wim
			;;
		xpress|lzx|lzms|esd|swm)
			gpt_disk "$run/target.img" "$run/blank.ntfs" microsoft-basic-data WIM-TARGET
			extra=()
			case $name in
				esd) archive=solid.esd;;
				swm) archive=split.swm; extra+=( '--ref=/wim-data/split*.swm' );;
				*) archive=$name.wim;;
			esac
			guest "$name" apply "/wim-data/$archive" 1 "$target" --check --strict-acls --norpfix "${extra[@]}"
			read_partition "$run/target.img" "$run/applied.ntfs" 64
			check_ntfs "$name" "$run/applied.ntfs"
			;;
		capture)
			gpt_disk "$run/target.img" "$run/source.ntfs" microsoft-basic-data WIM-TARGET
			truncate -s 32M "$run/blank-output.img"
			gpt_disk "$run/output.img" "$run/blank-output.img" linux WIM-OUTPUT
			guest capture capture "$target" /tmp/captured.wim --compress=LZX --threads=2 --strict-acls --norpfix --check
			grep -aq 'Using LZX compression with 2 threads' "$run/capture.serial.log"
			grep -aq '^WIMLIB_CAPTURE_EXPORTED' "$run/capture.serial.log"
			size=$(od -An -tu8 -j "$(( offset * 512 ))" -N8 "$run/output.img")
			(( size > 0 && size <= 32 * 1024 * 1024 - 512 ))
			dd if="$run/output.img" of="$run/captured.wim" bs=1M skip="$(( (offset + 1) * 512 ))B" count="${size// /}B" status=none
			"$wim" verify "$run/captured.wim" >"$run/verify-capture.log" 2>&1
			cp --sparse=always "$run/blank.ntfs" "$run/applied.ntfs"
			"$wim" apply "$run/captured.wim" 1 "$run/applied.ntfs" --check --strict-acls --norpfix >"$run/capture-apply.log" 2>&1
			check_ntfs capture "$run/applied.ntfs"
			;;
		benchmark)
			mkdir "$run/data/bench"
			python3 - "$run/data/bench/payload.bin" <<'PY'
import hashlib
import sys
with open(sys.argv[1], "wb") as f:
    for n in range(1024):
        f.write(hashlib.shake_256(n.to_bytes(4, "little")).digest(1024 * 1024))
PY
			sha256sum "$run/data/bench/payload.bin" | cut -d' ' -f1 >"$run/benchmark.sha256"
			"$wim" capture "$run/data/bench" "$run/data/bench.wim" --compress=none >"$run/make-bench.log" 2>&1
			rm -r "$run/data/bench"
			# The data disk is disposable and local to O=.
			data_disk 1152
			new_ntfs "$run/large.ntfs" 1280M >>"$run/mkntfs.log" 2>&1
			gpt_disk "$run/target.img" "$run/large.ntfs" microsoft-basic-data WIM-TARGET
			if [[ ${WIMLIB_BASE_IMAGES:-} ]]; then
				cp --reflink=auto --sparse=always "$run/target.img" "$run/blank-target.img"
			fi
			loop=$("${sudo_cmd[@]}" losetup --find --show "$run/large.ntfs")
			mkdir "$run/host-source"
			source_loop=$("${sudo_cmd[@]}" losetup --read-only --find --show \
				--offset 1M --sizelimit 1152M "$run/data.img")
			"${sudo_cmd[@]}" mount -t ext4 -o ro,noload "$source_loop" "$run/host-source"
			source_mounted=1
			linux_stats() {
				local phase=$1 dev
				for dev in "$source_loop" "$loop"; do
					printf 'Linux %s %s ' "$phase" "$dev"
					cat "/sys/class/block/${dev##*/}/stat"
				done
			}
			linux_stats before >"$run/benchmark.linux-block.log"
			TIMEFORMAT='wall=%R user=%U system=%S cpu=%P%%'
			{ time "${sudo_cmd[@]}" "$fixture" apply "$run/host-source/bench.wim" 1 "$loop" \
				>"$run/benchmark.host.log" 2>&1; } 2>"$run/benchmark.host.time"
			linux_stats after >>"$run/benchmark.linux-block.log"
			if [[ ${WIMLIB_TRACE:-0} == 1 ]]; then
				# Trace a separate identically formatted target to avoid timing ptrace.
				"${sudo_cmd[@]}" losetup -d "$loop"
				loop=
				new_ntfs "$run/large.ntfs" 1280M >>"$run/mkntfs.log" 2>&1
				loop=$("${sudo_cmd[@]}" losetup --find --show "$run/large.ntfs")
				"${sudo_cmd[@]}" strace -f -yy -s 0 -e trace=openat,pread64,pwrite64 \
					-o "$run/benchmark.linux-syscalls.log" "$fixture" apply \
					"$run/host-source/bench.wim" 1 "$loop" >"$run/benchmark.host-trace.log" 2>&1
			fi
			"${sudo_cmd[@]}" umount "$run/host-source"
			source_mounted=0
			"${sudo_cmd[@]}" losetup -d "$source_loop"
			source_loop=
			"${sudo_cmd[@]}" losetup -d "$loop"
			loop=
			printf 'Linux host: '
			cat "$run/benchmark.host.time"
			if [[ ${WIMLIB_BASE_IMAGES:-} ]]; then
				benchmark_guest benchmark-base "$WIMLIB_BASE_IMAGES"
				mv -f "$run/blank-target.img" "$run/target.img"
			fi
			benchmark_guest benchmark "$images"
			;;
		*) echo "unknown WIM test: $name" >&2; exit 2;;
	esac
	echo "PASS $name"
done
