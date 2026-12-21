#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Host checks for auxkexec-load's planning: run it in dry-run mode on a
# fixture tree, /proc/iomem listing and CMA debugfs directory, and check what
# it places, reserves, refuses and writes.
#   native/tests/host-test.sh [LOADER]   (default: cmake-build native/ here)
# Needs cc, cmake, dtc, fdtget, sha256sum and python3. Prints PASS/FAIL per check.
# The command line is a thin wrapper, so this tests libauxkexec-load.
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0
pass=0

check() {	# check NAME COMMAND...
	local name=$1
	shift
	if "$@" >/dev/null 2>&1; then
		echo "PASS: $name"
		pass=$((pass + 1))
	else
		echo "FAIL: $name"
		fail=$((fail + 1))
	fi
}

loader=${1:-}
if [ -z "$loader" ]; then
	# a LOADER given instead must be built the same way: AKL_HOST_TEST lets
	# fixtures stand in for what the loader reads from the running system
	cmake -S "$here" -B "$work/build" -DCMAKE_BUILD_TYPE=Release -DAKL_HOST_TEST=ON >/dev/null &&
		cmake --build "$work/build" >/dev/null || exit 1
	loader=$work/build/auxkexec-load
fi
usage_error() {
	local mode=$1 cmdline=$2 rc
	"$loader" "$mode" "$cmdline" >"$work/out" 2>&1
	rc=$?
	[ "$rc" -eq 2 ]
}
check "the command line reports a version" sh -c "\"\$0\" version | grep -q '^[0-9]'" "$loader"
for flag in debug debug= verbose verbose=; do
	check "the App validator rejects $flag" usage_error validate-app-cmdline \
		"qcom_ufs.readonly=1 $flag"
done
check "the command line accepts readonly and loglevel=6" \
	"$loader" validate-app-cmdline 'qcom_ufs.readonly=1 loglevel=6'
check "the App validator rejects duplicate readonly tokens" usage_error validate-app-cmdline \
	"qcom_ufs.readonly=1 qcom_ufs.readonly=1"
check "the App command line requires the readonly token" usage_error validate-app-cmdline loglevel=6
check "the standalone command line accepts loglevel=6 without App policy" \
	"$loader" validate-cmdline 'loglevel=6'
for flag in debug debug= verbose verbose=; do
	check "the standalone validator rejects $flag" usage_error validate-cmdline \
		"qcom_ufs.readonly=1 $flag"
done
check "the command line accepts readonly and loglevel=6" \
	"$loader" validate-cmdline 'qcom_ufs.readonly=1 loglevel=6'
check "the App validator rejects duplicate readonly tokens" usage_error validate-app-cmdline \
	"qcom_ufs.readonly=1 qcom_ufs.readonly=1"
check "the App validator requires exactly one readonly token" usage_error validate-app-cmdline loglevel=6
check "the standalone validator rejects bare debug" usage_error validate-cmdline \
	"qcom_ufs.readonly=1 debug"
check "the standalone validator rejects debug=" usage_error validate-cmdline \
	"qcom_ufs.readonly=1 debug="
check "the standalone validator rejects bare verbose" usage_error validate-cmdline \
	"qcom_ufs.readonly=1 verbose"
check "the standalone validator rejects verbose=" usage_error validate-cmdline \
	"qcom_ufs.readonly=1 verbose="
check "the command line accepts readonly and loglevel=6" \
	"$loader" validate-cmdline 'qcom_ufs.readonly=1 loglevel=6'

# image NAME TEXT_OFFSET IMAGE_SIZE FLAGS RES2 [FILE_SIZE]
image() {
	python3 -I - "$work/$1" "$2" "$3" "$4" "$5" "${6:-8192}" <<'EOF'
import struct, sys
path, text, size, flags, res2, length = sys.argv[1], *(int(v, 0) for v in sys.argv[2:])
head = struct.pack('<IIQQQQQQ4sI', 0, 0, text, size, flags, res2, 0, 0, b'ARM\x64', 0)
open(path, 'wb').write(head + bytes(length - len(head)))
EOF
}

# tree NAME EXTRA_RESERVED_NODES
tree() {
	cat > "$work/$1.dts" <<EOF
/dts-v1/;
/ {
	#address-cells = <2>;
	#size-cells = <2>;
	memory@a0000000 {
		device_type = "memory";
		reg = <0x0 0xa0000000 0x0 0x20000000>;
	};
	reserved-memory {
		#address-cells = <2>;
		#size-cells = <2>;
		ranges;
		carveout@a1000000 {
			reg = <0x0 0xa1000000 0x0 0x100000>;
			no-map;
		};
		dyn_nomap {
			size = <0x0 0x200000>;
			no-map;
		};
		linux,cma {
			compatible = "shared-dma-pool";
			reusable;
			size = <0x0 0x400000>;
		};
		$2
	};
	chosen {
		bootargs = "android";
		stdout-path = "serial0";
		kaslr-seed = <0x1 0x2>;
		rng-seed = <0x3>;
		linux,uefi-mmap-start = <0x0 0x1000>;
		linux,elfcorehdr = <0x0 0x2000 0x0 0x1000>;
		linux,initrd-start = <0xb74c0000>;
		linux,initrd-end = <0xb7f00000>;
	};
};
EOF
	dtc -q -I dts -O dtb -o "$work/$1.dtb" "$work/$1.dts"
}

# Android's view: the static carve-out and the dynamic no-map pool are
# outside System RAM; reserved children (kernel, initrd block) are not holes.
cat > "$work/iomem" <<'EOF'
a0000000-a0ffffff : System RAM
a1100000-a2ffffff : System RAM
  a2000000-a2ffffff : reserved
a3200000-bfffffff : System RAM
  a8010000-a9d6ffff : Kernel code
  b74c0000-b7ffffff : reserved
EOF
mkdir -p "$work/cma/linux,cma"
echo 0xb0000 > "$work/cma/linux,cma/base_pfn"
echo 1024 > "$work/cma/linux,cma/count"
printf 'x' > "$work/initramfs"
initramfs_expected=$(sha256sum "$work/initramfs" | awk '{print $1}')

run() {	# run TREE IMAGE [ARGS...]: dry run, output in $work/out, tree in $work/out.dtb
	local t=$1 i=$2
	local image_sha initramfs_sha
	shift 2
	image_sha=$(sha256sum "$work/$i" | awk '{print $1}')
	initramfs_sha=$(sha256sum "$work/initramfs" | awk '{print $1}')
	AKL_TEST_LIVE_FDT="$work/$t.dtb" "$loader" -n -m "$work/cma" -b none \
		-i "$work/iomem" -P none -G none -o "$work/out.dtb" -c auxos \
		-H "$image_sha" -J "$initramfs_sha" "$@" \
		"$work/$i" "$work/initramfs" >"$work/out" 2>&1
}
run_bare() {	# run_bare TREE IMAGE [ARGS...]: as run, without an initramfs
	local t=$1 i=$2
	local image_sha
	shift 2
	image_sha=$(sha256sum "$work/$i" | awk '{print $1}')
	AKL_TEST_LIVE_FDT="$work/$t.dtb" "$loader" -n -m "$work/cma" -b none \
		-i "$work/iomem" -P none -G none -o "$work/out.dtb" -c auxos \
		-H "$image_sha" "$@" \
		"$work/$i" >"$work/out" 2>&1
}
insmod() {
	local module=$1 params=${2:-} digest
	digest=$(sha256sum "$module" | awk '{print $1}') || return
	AKL_TEST_KALLSYMS="$work/kallsyms" "$loader" insmod "$module" "$params" "$digest"
}
insmod_with_digest() {
	AKL_TEST_KALLSYMS="$work/kallsyms" "$loader" insmod "$1" "${2:-}" "$3"
}
insmod_digest_fails() {
	local rc
	if insmod_with_digest "$1" "${2:-}" "$3" >"$work/out" 2>&1; then
		return 1
	else
		rc=$?
	fi
	[ "$rc" -eq 1 ]
}
insmod_fails() {
	if insmod "$1" "${2:-}" >"$work/out" 2>&1; then return 1; fi
	return 0
}
insmod_fails_with() {
	if insmod "$1" "${2:-}" >"$work/out" 2>&1; then return 1; fi
	grep -qF -- "$3" "$work/out"
}
has() { grep -qF -- "$1" "$work/out"; }
fails() { ! "$@"; }
prop() { fdtget "$@" "$work/out.dtb" 2>/dev/null; }

image good 0 0x400000 0x2 0
tree base ""
expected=$(sha256sum "$work/good" | awk '{print $1}')
ln -s "$work/good" "$work/image-link"
printf 'preserve this file\n' > "$work/protected.dtb"
ln -s "$work/protected.dtb" "$work/out-link.dtb"

output_symlink_refused() {
	local rc
	AKL_TEST_LIVE_FDT="$work/base.dtb" "$loader" -n -m "$work/cma" -b none \
		-i "$work/iomem" -P none -G none -o "$work/out-link.dtb" -c auxos \
		-H "$expected" -J "$initramfs_expected" "$work/good" "$work/initramfs" \
		>"$work/out" 2>&1
	rc=$?
	[ "$rc" -eq 1 ] && [ "$(cat "$work/protected.dtb")" = "preserve this file" ]
}
fifo_rejected() {
	local rc
	timeout 10 env AKL_TEST_LIVE_FDT="$work/base.dtb" "$loader" -n -m "$work/cma" \
		-b none -i "$work/iomem" -P none -G none -c auxos -H "$expected" \
		-J "$initramfs_expected" -k "$work/keys-fifo" "$work/good" "$work/initramfs" \
		>"$work/out" 2>&1
	rc=$?
	[ "$rc" -eq 1 ] && grep -qF "not a regular file" "$work/out"
}
empty_initramfs_rejected() {
	local rc
	AKL_TEST_LIVE_FDT="$work/base.dtb" "$loader" -n -m "$work/cma" -b none \
		-i "$work/iomem" -P none -G none -c a -H "$expected" -J "$empty_expected" \
		"$work/good" "$work/empty" >"$work/out" 2>&1
	rc=$?
	[ "$rc" -eq 1 ] && grep -qF "the initramfs is empty" "$work/out"
}
verify_file_status() {
	local rc
	if "$loader" verify-file "$1" "$2" >"$work/out" 2>&1; then
		rc=0
	else
		rc=$?
	fi
	[ "$rc" -eq "$3" ]
}
# the default plan, BSS past the file included in the Image's destination
check "plans the default layout" run base good -a 0xa8200000
check "Image destination covers image_size" has "Image     [0xa8200000, 0xa8600000)"
check "initramfs and tree sit in the bootloader's reserved block" \
	sh -c "grep -qF 'initramfs [0xb7fff000' '$work/out' && grep -qF 'tree      [0xb7c00000' '$work/out'"
check "the dynamic no-map hole is reserved" has "reserved  gap                          [0xa3000000, 0xa3200000)"
check "the static carve-out is not reserved twice" sh -c "! grep -q 'gap.*0xa1000000' '$work/out'"
check "the CMA pool is pinned where Android put it" has "pinned    linux,cma                    [0xb0000000, 0xb0400000)"
check "the gap is a memreserve in the tree" sh -c "fdtdump '$work/out.dtb' 2>/dev/null | grep -q '/memreserve/ 0xa3000000 0x200000;'"
check "bootargs is the AuxOS command line" sh -c "fdtget -t s '$work/out.dtb' /chosen bootargs | grep -q '^auxos'"
check "stdout-path stays" sh -c "[ \"\$(fdtget -t s '$work/out.dtb' /chosen stdout-path)\" = serial0 ]"
for p in kaslr-seed rng-seed linux,uefi-mmap-start linux,elfcorehdr; do
	check "/chosen $p is dropped" sh -c "! fdtget '$work/out.dtb' /chosen $p"
done
check "initrd-start points at the new initramfs" sh -c "[ \"\$(fdtget -t x '$work/out.dtb' /chosen linux,initrd-start)\" = '0 b7fff000' ]"

# -k: Android's adb_keys follow the initramfs as a newc cpio. 1 byte padded
# to 4, then etc 116, etc/adb 120, etc/adb/adb_keys 128+20, TRAILER!!! 124
printf 'ssh-rsa AAAA host\n' > "$work/adb_keys"
check "-k hands Android's adb_keys over" run base good -a 0xa8200000 -k "$work/adb_keys"
check "-k says how much it hands over" has "adb keys: 18 bytes from"
check "the initrd ends after the adb_keys cpio" sh -c "[ \"\$(fdtget -t x '$work/out.dtb' /chosen linux,initrd-end)\" = '0 b7fff200' ]"
check "a missing adb_keys adds nothing" run base good -a 0xa8200000 -k "$work/no-adb-keys"
check "the initrd is the initramfs alone without adb_keys" sh -c "[ \"\$(fdtget -t x '$work/out.dtb' /chosen linux,initrd-end)\" = '0 b7fff001' ]"
# AuxOS's adbd reads at most 32768 bytes; only a missing file means no keys
head -c 32768 /dev/zero | tr '\0' 'k' > "$work/keys-max"
head -c 32769 /dev/zero | tr '\0' 'k' > "$work/keys-over"
check "adb_keys of 32768 bytes are handed over" run base good -a 0xa8200000 -k "$work/keys-max"
check "adb_keys over 32768 bytes are refused" fails run base good -k "$work/keys-over"
check "the adb_keys size limit is reported" has "larger than the 32768 bytes"
ln -sf "$work/adb_keys" "$work/keys-link"
check "an adb_keys symlink is not followed" fails run base good -k "$work/keys-link"
check "an image symlink is not followed" sh -c "\"\$0\" verify-file '$work/keys-link' '$expected' >/dev/null 2>&1; [ \$? -eq 1 ]" "$loader"
mkfifo "$work/keys-fifo"
check "an adb_keys FIFO is refused without blocking" fifo_rejected
check "an unreadable adb_keys path stops the load" fails run base good -k "$work"
# the tree is always the running kernel's: no option names another
check "-t is a usage error" sh -c "AKL_TEST_LIVE_FDT='$work/base.dtb' \"\$0\" -n -t '$work/base.dtb' -c a '$work/good' >/dev/null 2>&1; [ \$? -eq 2 ]" "$loader"
check "-l is a usage error" sh -c "AKL_TEST_LIVE_FDT='$work/base.dtb' \"\$0\" -n -l '$work/base.dtb' -c a '$work/good' >/dev/null 2>&1; [ \$? -eq 2 ]" "$loader"
cp "$work/base.dtb" "$work/short.dtb" && truncate -s 64 "$work/short.dtb"
check "a live tree shorter than its header says is refused" fails run short good
check "the short live tree is identified" has "not a valid FDT"

# -a auto: the module places all three when arming; a dry run only sizes them
check "-a auto plans without addresses" run base good -a auto -R
check "-a auto leaves placement to the module" has "placement: by the module when arming"

# fail closed on placements the loader cannot know
tree plain "dyn_plain { size = <0x0 0x100000>; };"
check "an unplaced plain dynamic node is refused" fails run plain good
check "the refusal names the node" has "dyn_plain has no known placement"
check "a CMA pool without its debugfs entry is refused" fails run base good -m none
check "the missing CMA placement is identified" has "linux,cma has no known placement"

# the Image header, field by field
image big 0 0x400000 0x3 0
image nosize 0 0 0x2 0
image res2 0 0x400000 0x2 1
image short 0 0x1000 0x2 0
image pages64k 0 0x400000 0x6 0
image flagbits 0 0x400000 0x12 0
image offset 0x80000 0x400000 0x2 0
for bad in big nosize res2 short pages64k flagbits; do
	check "Image header '$bad' is refused" fails run base "$bad"
done
check "text_offset 0 at a non-2 MB base is refused" fails run base good -a 0xa8080000
check "text_offset 0x80000 at 0xa8080000 is planned" run base offset -a 0xa8080000
check "-a auto refuses a nonzero text_offset" fails run base offset -a auto -R
check "-a auto names the text_offset rule" has "needs text_offset 0"

# the loader's own range check, and -f leaving it to the module
check "an Image over a reserved carve-out is refused" fails run base good -a 0xb0000000
check "-f skips the loader's range check" run base good -a 0xb0000000 -f
check "-f says the module decides" has "the module alone decides"

# no initramfs: the tree takes the block below the limit, /chosen gets none
check "plans without an initramfs" run_bare base good -a 0xa8200000
check "says there is no initramfs" has "initramfs none"
check "the tree sits below the initramfs limit" has "tree      [0xb7e00000"
for p in linux,initrd-start linux,initrd-end; do
	check "/chosen $p from Android is dropped" sh -c "! fdtget '$work/out.dtb' /chosen $p"
done
check "-a auto plans without an initramfs" run_bare base good -a auto -R
check "-a auto sizes no initramfs" has "initramfs none"
printf '' > "$work/empty"
empty_expected=$(sha256sum "$work/empty" | awk '{print $1}')
check "an empty initramfs file is refused" empty_initramfs_rejected

# the bootloader's parameters come from the given files
printf 'console=ttyMSM0 androidboot.serialno=ABC123 mem=7G\n' > "$work/cmdline"
check "bootloader keys are appended" run base good -a 0xa8200000 -P "$work/cmdline"
check "serialno and mem reach bootargs" sh -c "fdtget -t s '$work/out.dtb' /chosen bootargs | grep -qx 'auxos androidboot.serialno=ABC123 mem=7G'"
printf 'androidboot.slot_suffix = "_b"\n' > "$work/bootconfig"
check "bootconfig keys are appended" run base good -a 0xa8200000 -G "$work/bootconfig"
check "slot_suffix reaches bootargs" sh -c "fdtget -t s '$work/out.dtb' /chosen bootargs | grep -qx 'auxos androidboot.slot_suffix=_b'"

# options that do not go together
check "-r without -a auto is a usage error" sh -c \
	"AKL_TEST_LIVE_FDT='$work/base.dtb' \"\$0\" -n -c a -r 64 '$work/good' >/dev/null 2>&1; [ \$? -eq 2 ]" \
	"$loader"
check "-R with -r is a usage error" sh -c \
	"AKL_TEST_LIVE_FDT='$work/base.dtb' \"\$0\" -n -c a -a auto -R -r 64 '$work/good' >/dev/null 2>&1; [ \$? -eq 2 ]" \
	"$loader"
check "-a auto without -r or -R is a usage error" sh -c \
	"AKL_TEST_LIVE_FDT='$work/base.dtb' \"\$0\" -n -P none -G none -c a -a auto '$work/good' >/dev/null 2>&1; [ \$? -eq 2 ]" \
	"$loader"
for flag in nodebug noverbose nodebug=1 noverbose=0 \
	Nodebug nOdebug NOdebug Noverbose nOverbose NOverbose NOdebug=1 NOverbose=0; do
	check "validate-cmdline rejects $flag" sh -c \
		"\"\$0\" validate-cmdline 'qcom_ufs.readonly=1 $flag' >/dev/null 2>&1; [ \$? -eq 2 ]" \
		"$loader"
	check "native loader rejects $flag" fails run base good -c "$flag"
done
check "loglevel above 6 is a usage error" fails run base good -c "console=tty0 loglevel=7"
check "an invalid loglevel is a usage error" fails run base good -c loglevel=-1
check "loglevel 6 is accepted" run base good -c loglevel=6
check "loglevel 6 reaches bootargs" has "bootargs  loglevel=6"
printf 'loglevel=7\n' > "$work/cmdline7"
check "a bootloader loglevel above 6 is a usage error" fails run base good -P "$work/cmdline7" -p loglevel
check "an image symlink is not followed" fails run base image-link
check "image digest mismatch is refused" fails run base good \
	-H 0000000000000000000000000000000000000000000000000000000000000000
check "initramfs digest mismatch is refused" fails run base good \
	-J 0000000000000000000000000000000000000000000000000000000000000000
check "an output-tree symlink is not followed" output_symlink_refused

check "SHA-256 digest matches payload bytes" "$loader" verify-file "$work/good" "$expected"
check "SHA-256 digest mismatch is refused" verify_file_status "$work/good" \
	0000000000000000000000000000000000000000000000000000000000000000 1
check "invalid SHA-256 metadata is refused" verify_file_status "$work/good" short 2
printf 'ffffffc080000000 T printk\n' > "$work/kallsyms"
printf 'not an ELF module\n' > "$work/module"
check "insmod of a non-ELF file is refused" insmod_fails "$work/good"
check "insmod rejects a payload with a tampered digest" insmod_digest_fails \
	"$work/module" "" "0000000000000000000000000000000000000000000000000000000000000000"

# insmod's ELF checks: section and string offsets that wrap or run past the file
printf 'ffffffc080000000 T printk\n' > "$work/kallsyms"
python3 -I - "$work" <<'EOF'
import struct, sys
w = sys.argv[1]
def ehdr(shoff, shnum):
    e = bytearray(64)
    e[0:4] = b'\x7fELF'; e[4] = 2; e[5] = 1; e[6] = 1
    struct.pack_into('<HHIQQQIHHHHHH', e, 16, 1, 183, 1, 0, 0, shoff, 0, 64, 0, 0, 64, shnum, 0)
    return e
def shdr(typ, off, size, link=0):
    return struct.pack('<IIQQQQIIQQ', 0, typ, 0, 0, off, size, link, 0, 8, 24)
# e_shoff so large that e_shoff + e_shnum * 64 wraps to a small number
open(w + '/elf-shoff-wrap', 'wb').write(ehdr(0xffffffffffffffc0, 2) + bytes(64))
# a symbol table whose sh_offset + sh_size wraps
body = ehdr(64, 3) + shdr(0, 0, 0) + shdr(2, 0xfffffffffffffff8, 0x10, 2) + shdr(3, 0, 1)
open(w + '/elf-sym-wrap', 'wb').write(body)
# an undefined symbol whose st_name points past its string table
syms = bytes(24) + struct.pack('<IBBHQQ', 0x7fffff00, 0x10, 0, 0, 0, 0)
strtab = b'\0printk\0'
shoff = 64
symoff = shoff + 3 * 64
stroff = symoff + len(syms)
body = ehdr(shoff, 3) + shdr(0, 0, 0) + shdr(2, symoff, len(syms), 2) + shdr(3, stroff, len(strtab))
open(w + '/elf-name-past', 'wb').write(body + syms + strtab)
EOF
for f in elf-shoff-wrap elf-sym-wrap elf-name-past; do
	check "insmod refuses $f cleanly" insmod_fails "$work/$f"
done
check "a wrapped section header table is not an ELF64 module" \
	insmod_fails_with "$work/elf-shoff-wrap" "" "not an ELF64 module"
check "a wrapped symbol table runs past the file" \
	insmod_fails_with "$work/elf-sym-wrap" "" "runs past the file"
check "a symbol name past its string table is refused" \
	insmod_fails_with "$work/elf-name-past" "" "runs past its string table"

# 64-bit payload size/offset overflow checks
python3 -I - "$work" <<'EOF'
import struct, sys
w = sys.argv[1]
for name, size in [
    ("wrap-align", 0xfffffffffffff800),
    ("wrap-end", 0xffffffff60000000),
]:
    hdr = struct.pack("<IIQQQQQQ4sI", 0, 0, 0, size, 0x2, 0, 0, 0, b"ARM\x64", 0)
    open(f"{w}/{name}", "wb").write(hdr + bytes(8192 - len(hdr)))
EOF
for bad_wrap in wrap-align wrap-end; do
	wrap_sha=$(sha256sum "$work/$bad_wrap" | awk '{print $1}')
	rm -f "$work/$bad_wrap.dtb"
	check "overflowing image_size ($bad_wrap) is refused" fails run base "$bad_wrap" \
		-H "$wrap_sha" -o "$work/$bad_wrap.dtb"
	check "overflowing image_size ($bad_wrap) writes no tree" sh -c \
		"[ ! -e '$work/$bad_wrap.dtb' ]"
done

# MF2: system/proc/sysfs paths refuse symlinks and FIFOs
ln -sf "$work/iomem" "$work/iomem-link"
check "iomem symlink is refused" fails run base good -i "$work/iomem-link"
ln -sf "$work/cmdline" "$work/cmdline-link"
check "proc cmdline symlink is refused" fails run base good -P "$work/cmdline-link"
ln -sf "$work/bootconfig" "$work/bootconfig-link"
check "proc bootconfig symlink is refused" fails run base good -G "$work/bootconfig-link"
printf '00000001\tsecure\n' > "$work/bufinfo-real"
ln -sf "$work/bufinfo-real" "$work/bufinfo-link"
check "bufinfo symlink is refused" fails run base good -b "$work/bufinfo-link"
mkfifo "$work/bufinfo-fifo"
check "bufinfo FIFO is refused without blocking" fails run base good -b "$work/bufinfo-fifo"
mkfifo "$work/cmdline-fifo"
check "proc cmdline FIFO is refused without blocking" fails run base good -P "$work/cmdline-fifo"
mkdir -p "$work/cma-link/dyn-cma"
printf '0xb8000\n' > "$work/cma-pfn-real"
printf '4096\n' > "$work/cma-link/dyn-cma/count"
ln -sf "$work/cma-pfn-real" "$work/cma-link/dyn-cma/base_pfn"
check "CMA debugfs symlink is not followed" fails run dyn good -m "$work/cma-link"

# r5-MF2: initrd limit/dtb underflow, ram_mb overflow, wrapped FDT & iomem ranges
check "initramfs limit underflow is refused" fails run base good -f -e 0x0
check "dtb below 2 MB underflow is refused" fails run base good -f -e 0x100000
check "-r ram_mb byte overflow is refused" fails run base good -a auto -r 0x1000000000000
cat > "$work/wrap-mem.dts" <<'EOF'
/dts-v1/;
/ {
	#address-cells = <2>;
	#size-cells = <2>;
	memory@a0000000 {
		device_type = "memory";
		reg = <0x0 0xa0000000 0x0 0x20000000 0xffffffff 0xfffff000 0x0 0x2000>;
	};
	reserved-memory { #address-cells = <2>; #size-cells = <2>; ranges; };
	chosen { bootargs = "android"; };
};
EOF
dtc -q -I dts -O dtb -o "$work/wrap-mem.dtb" "$work/wrap-mem.dts"
check "wrapped FDT /memory range is refused" fails run wrap-mem good
cat > "$work/wrap-rsv.dts" <<'EOF'
/dts-v1/;
/ {
	#address-cells = <2>;
	#size-cells = <2>;
	memory@a0000000 { device_type = "memory"; reg = <0x0 0xa0000000 0x0 0x20000000>; };
	reserved-memory {
		#address-cells = <2>;
		#size-cells = <2>;
		ranges;
		wrap@fffffffffffff000 { reg = <0xffffffff 0xfffff000 0x0 0x2000>; };
	};
	chosen { bootargs = "android"; };
};
EOF
dtc -q -I dts -O dtb -o "$work/wrap-rsv.dtb" "$work/wrap-rsv.dts"
check "wrapped FDT /reserved-memory range is refused" fails run wrap-rsv good
printf 'a0000000-bfffffff : System RAM\nffffffffffff0000-ffffffffffffffff : System RAM\n' \
	> "$work/iomem-wrap"
check "wrapped iomem UINT64_MAX end is refused" fails run base good -i "$work/iomem-wrap"
: > "$work/iomem-empty"
check "an iomem listing without System RAM is refused" fails run base good -i "$work/iomem-empty"

# M2/M3: malformed FDTs and fixed-size tables fail closed
python3 -I - "$work" <<'EOF'
import sys

w = sys.argv[1]

def put(name, text):
    with open(w + "/" + name + ".dts", "w") as f:
        f.write(text)

root = """/dts-v1/;
/ {
	#address-cells = <2>;
	#size-cells = <2>;
"""
mem = '\tmemory@a0000000 { device_type = "memory"; reg = <0x0 0xa0000000 0x0 0x20000000>; };\n'
chosen = '\tchosen { bootargs = "android"; };\n'

put("bad-ac", """/dts-v1/;
/ {
	#address-cells = <3>;
	#size-cells = <2>;
	memory@a0000000 { device_type = "memory"; reg = <0x0 0x0 0xa0000000 0x0 0x20000000>; };
	chosen { bootargs = "android"; };
};
""")
put("bad-sc", """/dts-v1/;
/ {
	#address-cells = <2>;
	#size-cells = <3>;
	memory@a0000000 { device_type = "memory"; reg = <0x0 0xa0000000 0x0 0x0 0x20000000>; };
	chosen { bootargs = "android"; };
};
""")
put("bad-reglen", """ /dts-v1/;
/ {
	#address-cells = <2>;
	#size-cells = <2>;
	memory@a0000000 { device_type = "memory"; reg = <0x0 0xa0000000 0x0 0x20000000 0x0>; };
	chosen { bootargs = "android"; };
};
""".lstrip())
put("empty-reg", root + mem + """	reserved-memory {
		#address-cells = <2>;
		#size-cells = <2>;
		ranges;
		dyn_empty { reg; };
	};
""" + chosen + "};\n")
put("bad-devtype", """/dts-v1/;
/ {
	#address-cells = <2>;
	#size-cells = <2>;
	memory@a0000000 {
		device_type = [6d 65 6d 6f 72 79];
		reg = <0x0 0xa0000000 0x0 0x20000000>;
	};
	chosen { bootargs = "android"; };
};
""")
put("bad-status", root + mem + """	reserved-memory {
		#address-cells = <2>;
		#size-cells = <2>;
		ranges;
		rsv@a1000000 {
			status = [6f 6b 61 79];
			reg = <0x0 0xa1000000 0x0 0x1000>;
		};
	};
""" + chosen + "};\n")
put("bad-rmem-cells", root + mem + """	reserved-memory {
		#address-cells = <3>;
		#size-cells = <2>;
		ranges;
		carveout@a1000000 { reg = <0x0 0x0 0xa1000000 0x0 0x100000>; };
		linux,cma {
			compatible = "shared-dma-pool";
			reusable;
			size = <0x0 0x400000>;
		};
	};
""" + chosen + "};\n")
nodes = "".join('\tmem%d@a0000000 { device_type = "memory"; reg = <0x0 0xa0000000 0x0 0x20000000>; };\n' % i for i in range(513))
put("many-mem", root + nodes + chosen + "};\n")
rsv = "/memreserve/ 0xa0000000 0x1000;\n" * 513
put("many-rsv", "/dts-v1/;\n" + rsv + """/ {
	#address-cells = <2>;
	#size-cells = <2>;
""" + mem + chosen + "};\n")
pairs = " ".join(["0x0 0xa1000000 0x0 0x1000"] * 513)
put("many-rmem", root + mem + """	reserved-memory {
		#address-cells = <2>;
		#size-cells = <2>;
		ranges;
		rsv@a1000000 { reg = <""" + pairs + """>; };
	};
""" + chosen + "};\n")
nodes = "".join('\t\tr%d@a1000000 { reg = <0x0 0xa1000000 0x0 0x1000>; };\n' % i for i in range(512))
put("gap-overflow", root + mem + """	reserved-memory {
		#address-cells = <2>;
		#size-cells = <2>;
		ranges;
""" + nodes + "\t};\n" + chosen + "};\n")
with open(w + "/iomem-many", "w") as f:
    f.write("a0000000-bfffffff : System RAM\n" * 513)
with open(w + "/iomem-gap", "w") as f:
    f.write("a0000000-a0ffffff : System RAM\na3200000-bfffffff : System RAM\n")
EOF
for t in bad-ac bad-sc bad-reglen empty-reg bad-devtype bad-status bad-rmem-cells many-mem many-rsv many-rmem gap-overflow; do
	dtc -q -I dts -O dtb -o "$work/$t.dtb" "$work/$t.dts" || exit 1
done
check "native loader refuses a root #address-cells over two" fails run bad-ac good
check "native loader refuses a root #size-cells over two" fails run bad-sc good
check "native loader refuses a partial reg cell pair" fails run bad-reglen good
check "native loader refuses a present-but-empty dynamic reg" fails run empty-reg good
check "native loader refuses an unterminated device_type" fails run bad-devtype good
check "native loader refuses an unterminated reserved-memory status" fails run bad-status good
check "native loader refuses reserved-memory cells over two" fails run bad-rmem-cells good
check "native loader refuses more than 512 memory ranges" fails run many-mem good
check "native loader refuses more than 512 memreserve entries" fails run many-rsv good
check "native loader refuses more than 512 reserved-memory ranges" fails run many-rmem good
check "native loader refuses more than 512 System RAM entries" \
	fails run base good -i "$work/iomem-many"
check "native loader refuses a gap reservation past the region table" \
	fails run gap-overflow good -i "$work/iomem-gap"

echo "host-test: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
