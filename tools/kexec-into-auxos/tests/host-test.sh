#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Host checks for kexec-into-auxos-load's planning: run it in dry-run mode on a
# fixture tree, /proc/iomem listing and CMA debugfs directory laid out like
# a handheld's, and check what it places, reserves, refuses and writes.
#   tests/host-test.sh [LOADER]
# (default: build kexec-into-auxos-load-host here)
# Needs cc, dtc, fdtget and python3. Prints PASS/FAIL per check.
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
top=$(cd "$here/../.." && pwd)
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
	fdt=$top/libs/libfdt/upstream/libfdt
	loader=$work/kexec-into-auxos-load-host
	# KIA_HOST_TEST lets the fixtures stand in for /sys/firmware/fdt through
	# KIA_TEST_LIVE_FDT; a LOADER given instead must be built the same way
	cc -O2 -Wall -DKIA_HOST_TEST -I"$fdt" -I"$here" -o "$loader" "$here/kexec-into-auxos-load.c" \
		"$here/kexec-into-auxos-load-regions.c" "$here/kexec-into-auxos-load-tree.c" \
		"$here/kexec-into-auxos-load-payload.c" "$here/kexec-into-auxos-genl.c" \
		"$fdt"/fdt.c "$fdt"/fdt_ro.c "$fdt"/fdt_rw.c "$fdt"/fdt_wip.c \
		"$fdt"/fdt_strerror.c "$fdt"/fdt_addresses.c "$fdt"/fdt_check.c || exit 1
fi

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

run() {	# run TREE IMAGE [ARGS...]: dry run, output in $work/out, tree in $work/out.dtb
	local t=$1 i=$2
	shift 2
	KIA_TEST_LIVE_FDT="$work/$t.dtb" "$loader" -n -m "$work/cma" -b none \
		-i "$work/iomem" -o "$work/out.dtb" -c "auxos qcom_ufs.readonly=1" "$@" \
		"$work/$i" "$work/initramfs" >"$work/out" 2>&1
}
run_timed() {
	local t=$1 i=$2
	shift 2
	timeout 3 env KIA_TEST_LIVE_FDT="$work/$t.dtb" "$loader" -n -m "$work/cma" -b none \
		-i "$work/iomem" -o "$work/out.dtb" -c "auxos qcom_ufs.readonly=1" "$@" \
		"$work/$i" "$work/initramfs" >"$work/out" 2>&1
}
input_path_refused_quickly() {
	local rc
	if run_timed "$@"; then
		rc=0
	else
		rc=$?
	fi
	[ "$rc" -ne 0 ] && [ "$rc" -ne 124 ]
}
usage_error() {
	local rc
	if run "$1" "$2" -c "$3"; then
		return 1
	else
		rc=$?
	fi
	[ "$rc" -eq 2 ]
}
has() { grep -qF -- "$1" "$work/out"; }
fails() { ! "$@"; }
prop() { fdtget "$@" "$work/out.dtb" 2>/dev/null; }

image good 0 0x400000 0x2 0
tree base ""
ln -s "$work/good" "$work/image-link"
mkfifo "$work/image-fifo"

# the handheld-like plan, BSS past the file included in the Image's destination
# the scan's page decisions, built for the host
classify=$work/classify-test
if cc -O2 -Wall -I"$here" -o "$classify" "$here/tests/classify-test.c"; then
	while IFS= read -r line; do
		case "$line" in
		PASS:*) echo "$line"; pass=$((pass + 1));;
		*) echo "$line"; fail=$((fail + 1));;
		esac
	done < <("$classify")
else
	echo "FAIL: build the page decision checks"
	fail=$((fail + 1))
fi

module_srcs=()
for part in core stage place netlink jump scan bitmap late debug; do
	module_srcs+=("$here/kexec-into-auxos-$part.c")
done
check "nothing logs from the memory scan to the jump" python3 "$here/tests/no-log-window.py" "${module_srcs[@]}"

check "plans the handheld-like layout" run base good -a 0xa8200000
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
check "standalone loader refuses an Image symlink" fails run base image-link
check "standalone loader refuses an Image FIFO without blocking" \
	input_path_refused_quickly base image-fifo
printf 'preserve this tree target\n' > "$work/protected-tree.dtb"
ln -s "$work/protected-tree.dtb" "$work/out-link.dtb"
output_symlink_refused() {
	local rc
	if run base good -o "$work/out-link.dtb"; then
		rc=0
	else
		rc=$?
	fi
	[ "$rc" -ne 0 ] && [ -L "$work/out-link.dtb" ] &&
		[ "$(cat "$work/protected-tree.dtb")" = "preserve this tree target" ]
}
check "standalone loader refuses an output-tree symlink" output_symlink_refused

# -a auto: the module places all three when arming; a dry run only sizes them
check "-a auto plans without addresses" run base good -a auto -R
check "-a auto leaves placement to the module" has "placement: by the module when arming"

# fail closed on placements the loader cannot know
tree plain "dyn_plain { size = <0x0 0x100000>; };"
check "an unplaced plain dynamic node is refused" fails run plain good
check "the refusal names the node" has "dyn_plain has no known placement"
check "a CMA pool without its debugfs entry is refused" fails run base good -m none
check "the missing CMA placement is identified" has "linux,cma has no known placement"
mkdir -p "$work/cma-link/linux,cma"
ln -s "$work/cma/linux,cma/base_pfn" "$work/cma-link/linux,cma/base_pfn"
ln -s "$work/cma/linux,cma/count" "$work/cma-link/linux,cma/count"
check "standalone loader refuses CMA placement symlinks" fails run base good -m "$work/cma-link"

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
check "an Image over a reserved carve-out is refused" sh -c \
	"! KIA_TEST_LIVE_FDT='$work/base.dtb' \"\$0\" -n -m '$work/cma' -b none \
		-i '$work/iomem' -c 'qcom_ufs.readonly=1' -a 0xb0000000 \
		'$work/good' '$work/initramfs'" "$loader"
check "-f skips the loader's range check" run base good -a 0xb0000000 -f
check "-f says the module decides" has "the module alone decides"

# -R: the full-memory tree the module fills in at the jump
check "-R plans the full-memory tree at a fixed placement" run base good -a 0xa8200000 -R
check "-R names the bitmap and its offset" has "memory    kept; unusable-memory bitmap"
cat >"$work/fullmem.py" <<'EOF'
import re, subprocess, sys
out, dtb, base = sys.argv[1], sys.argv[2], sys.argv[3]
m = re.search(r"unusable-memory bitmap (\d+) bytes at tree offset (0x[0-9a-f]+)", open(out).read())
room, bitmap_off = int(m[1]), int(m[2], 16)
blob = open(dtb, "rb").read()
def get(tree, path, prop, kind="x"):
    r = subprocess.run(["fdtget", "-t", kind, tree, path, prop], capture_output=True, text=True)
    return r.stdout.split() if r.returncode == 0 else None
assert get(dtb, "/memory@a0000000", "reg") == get(base, "/memory@a0000000", "reg"), "/memory is handed over as it is"
assert get(dtb, "/chosen", "auxiliaryos,kexec-handover", "s") is not None, "the tree carries the handover marker"
bits = blob[bitmap_off:bitmap_off + room]
assert len(bits) == room and bits == bytes(room), "the unusable-memory bitmap room is zeroed, whole, at its offset"
assert 24 + 64 * 16 < room <= 24 + 64 * 16 + (32 << 30) // 4096 // 8 and room % 4 == 0, "the bitmap room holds the table and at most 32 GiB of bits: %d" % room
assert len(get(dtb, "/chosen", "auxiliaryos,unusable-memory")) * 4 == room, "the bitmap property is its room"
shared = get(dtb, "/chosen", "auxiliaryos,shared-memory")
assert len(shared) * 4 == 8 + 255 * 16 and not any(int(c, 16) for c in shared), "the list of shared memory has its room, zeroed: no list yet"
assert get(dtb, "/chosen", "auxiliaryos,hotplug-memory") is None and get(dtb, "/chosen", "auxiliaryos,hotplug-bitmap") is None, "no hotplug list or bitmap"
EOF
check "-R tree: /memory kept, marker and the unusable-memory bitmap room" python3 "$work/fullmem.py" "$work/out" "$work/out.dtb" "$work/base.dtb"
check "-R with -a auto leaves the placement to the module" run base good -a auto -R

# The RTC reference: rtc0's counter and CLOCK_REALTIME, read together, on
# rtc0's own node of the handed-over tree. -C fixes the clock for the test.
cp "$work/base.dtb" "$work/rtc.dtb"
fdtput -c "$work/rtc.dtb" /pmic /pmic/rtc@6100
fdtput -t s "$work/rtc.dtb" /pmic/rtc@6100 compatible qcom,pmk8350-rtc
rtc_dir() {	# rtc_dir NAME COUNT [NODE]: a sysfs-like rtc directory
	mkdir -p "$work/$1/device" "$work/devicetree/base${3:-/pmic/rtc@6100}"
	printf '%s\n' "$2" > "$work/$1/since_epoch"
	[ "${3-x}" = "" ] || ln -sfn "$work/devicetree/base${3:-/pmic/rtc@6100}" "$work/$1/device/of_node"
}
rtc_dir rtc0 146473
rtc_ref() { prop -t u /pmic/rtc@6100 auxos,rtc-reference; }
no_ref() { [ -z "$(rtc_ref)" ] && has "rtc       no reference: $1"; }
check "a set clock plans with rtc0" run rtc good -k "$work/rtc0" -C 1797602183
check "rtc0's node gets its counter and UTC" sh -c "[ \"\$(fdtget -t u '$work/out.dtb' /pmic/rtc@6100 auxos,rtc-reference)\" = '146473 1797602183' ]"
check "the loader names the reference" has "rtc       reference 146473,1797602183 on /pmic/rtc@6100"
check "AuxOS's raw counter plus the pair's offset is UTC" \
	sh -c "set -- \$(fdtget -t u '$work/out.dtb' /pmic/rtc@6100 auxos,rtc-reference) && [ \$((146533 + \$2 - \$1)) -eq 1797602243 ]"
check "the source tree keeps no reference" fails fdtget "$work/rtc.dtb" /pmic/rtc@6100 auxos,rtc-reference
check "/chosen gets no RTC property" sh -c "! fdtget -l '$work/out.dtb' /chosen | grep -q rtc && ! fdtget -p '$work/out.dtb' /chosen | grep -q rtc"
check "the real clock is sampled" run rtc good -k "$work/rtc0"
check "the sampled UTC is now" sh -c "set -- \$(fdtget -t u '$work/out.dtb' /pmic/rtc@6100 auxos,rtc-reference) && now=\$(date +%s) && [ \$1 -eq 146473 ] && [ \$2 -ge \$((now - 10)) ] && [ \$2 -le \$now ]"
check "a clock before the build year plans without a reference" run rtc good -k "$work/rtc0" -C 1600000000
check "a clock before the build year is not a reference" no_ref "CLOCK_REALTIME 1600000000 is before"
check "a clock past 32 bits plans without a reference" run rtc good -k "$work/rtc0" -C 4294967296
check "the 32-bit limit is the reason" no_ref "CLOCK_REALTIME 4294967296 does not fit"
rtc_dir ahead 1797700000
check "a counter ahead of UTC is not a reference" run rtc good -k "$work/ahead" -C 1797602183
check "a counter ahead of UTC names the negative offset" no_ref "rtc0 counter 1797700000 is past UTC"
rtc_dir garbage 12ab
check "an unreadable counter is not a reference" run rtc good -k "$work/garbage" -C 1797602183
check "an unreadable counter is named" no_ref "cannot read"
rtc_dir wide 4294967296
check "a counter past 32 bits is not a reference" run rtc good -k "$work/wide" -C 1797602183
check "a counter past 32 bits is named" no_ref "cannot read"
rtc_dir nonode 146473 ""
check "an rtc0 without a tree node is not a reference" run rtc good -k "$work/nonode" -C 1797602183
check "an rtc0 without a tree node is named" no_ref "rtc0 has no device tree node"
rtc_dir elsewhere 146473 /soc/rtc@0
check "an rtc0 node missing from the tree is not a reference" run rtc good -k "$work/elsewhere" -C 1797602183
check "an rtc0 node missing from the tree is named" no_ref "rtc0's node /soc/rtc@0 is not in the tree"
check "no rtc0 plans without a reference" run rtc good -k "$work/missing" -C 1797602183
check "no rtc0 is named" no_ref "cannot read"
check "-k none plans without a reference" run rtc good -k none -C 1797602183
check "-k none adds no reference" sh -c "[ -z \"\$(fdtget -t u '$work/out.dtb' /pmic/rtc@6100 auxos,rtc-reference 2>/dev/null)\" ] && ! grep -q '^rtc ' '$work/out'"
fdtput "$work/rtc.dtb" /pmic/rtc@6100 qcom,uefi-rtc-info
check "a firmware offset keeps its own calibration" run rtc good -k "$work/rtc0" -C 1797602183
check "a firmware offset is named" no_ref "/pmic/rtc@6100 has its own offset"
fdtput -d "$work/rtc.dtb" /pmic/rtc@6100 qcom,uefi-rtc-info
fdtput -t s "$work/rtc.dtb" /pmic/rtc@6100 nvmem-cell-names offset
check "an NVMEM offset keeps its own calibration" run rtc good -k "$work/rtc0" -C 1797602183
check "an NVMEM offset is named" no_ref "/pmic/rtc@6100 has its own offset"
fdtput -d "$work/rtc.dtb" /pmic/rtc@6100 nvmem-cell-names
fdtput -t u "$work/rtc.dtb" /pmic/rtc@6100 auxos,rtc-reference 1 2
check "a stale reference plans" run rtc good -k "$work/rtc0" -C 1797602183
check "a stale reference gives way to this sample" sh -c "[ \"\$(fdtget -t u '$work/out.dtb' /pmic/rtc@6100 auxos,rtc-reference)\" = '146473 1797602183' ]"
fdtput -d "$work/rtc.dtb" /pmic/rtc@6100 auxos,rtc-reference
# a read that takes longer than the window, every try: a FIFO's writer waits
mkdir -p "$work/slow/device"
ln -sfn "$work/devicetree/base/pmic/rtc@6100" "$work/slow/device/of_node"
mkfifo "$work/slow/since_epoch"
( for _ in 1 2 3 4; do { sleep 0.3; echo 146473; } > "$work/slow/since_epoch"; done ) &
slow_writer=$!
check "a slow rtc0 read is not a reference" run rtc good -k "$work/slow" -C 1797602183
check "a slow rtc0 read is named" no_ref "rtc0 read took"
kill "$slow_writer" 2>/dev/null
wait "$slow_writer" 2>/dev/null
# without the module the netlink family is absent: asking fails, nothing hangs
check "-s fails when the kexec-into-auxos family is absent" \
	fails "$loader" -s
check "-d fails when the kexec-into-auxos family is absent" \
	fails "$loader" -d

# M5: the generic-netlink client resolves the family again after a reload
genl_reload=$work/genl-reload-test
if cc -O2 -Wall -I"$here" -o "$genl_reload" "$here/tests/genl-reload-test.c"; then
	"$genl_reload" > "$work/genl-reload.out" 2>&1
	genl_rc=$?
	while IFS= read -r line; do
		case "$line" in
		PASS:*) echo "$line"; pass=$((pass + 1));;
		FAIL:*) echo "$line"; fail=$((fail + 1));;
		esac
	done < "$work/genl-reload.out"
	if [ "$genl_rc" -ne 0 ] && ! grep -q '^FAIL:' "$work/genl-reload.out"; then
		echo "FAIL: the generic-netlink reload test exited $genl_rc"
		fail=$((fail + 1))
	fi
else
	echo "FAIL: build the generic-netlink reload checks"
	fail=$((fail + 1))
fi

# build-gki.sh --check: KMI layout, vermagic, exact version and srcversion
fake_module() {	# fake_module NAME STRUCT_MODULE_SIZE VERMAGIC [EXTRA_MODINFO]
	cat > "$work/$1.c" <<EOF
char this_module[$2] __attribute__((section(".gnu.linkonce.this_module"))) = { 1 };
const char versions[] __attribute__((section("__versions"))) = "";
const char modinfo[] __attribute__((section(".modinfo"))) = "vermagic=$3${4:-}";
EOF
	cc -c -o "$work/$1.o" "$work/$1.c"
}
gki_magic="6.6.127-4k-g46a034eca005-dirty SMP preempt mod_unload modversions aarch64"
gki_version=2026.12.21.r0123456789ab
gki_meta="\0version=$gki_version\0srcversion=0123456789ABCDEF0123456"
gki_wrong_meta='\0version=2026.12.21.rdeadbeefdead\0srcversion=0123456789ABCDEF0123456'
fake_module gki-ok 0x600 "$gki_magic" "$gki_meta"
fake_module gki-size 0x5c0 "$gki_magic" "$gki_meta"
fake_module gki-line 0x600 "6.1.99-android14-11 SMP preempt mod_unload modversions aarch64" "$gki_meta"
fake_module gki-wrongver 0x600 "$gki_magic" "$gki_wrong_meta"
fake_module gki-nover 0x600 "$gki_magic" '\0srcversion=0123456789ABCDEF0123456'
fake_module gki-nosrcver 0x600 "$gki_magic" '\0version=2026.12.16.r0123456789ab'
fake_module gki-badsrcver 0x600 "$gki_magic" '\0version=2026.12.16.r0123456789ab\0srcversion=not-hex'
check "build-gki.sh --check passes the KMI's struct module and vermagic" \
	"$here/build-gki.sh" --check "$work/gki-ok.o" android15-6.6 "$gki_version"
check "build-gki.sh --check refuses another struct module size" \
	fails "$here/build-gki.sh" --check "$work/gki-size.o" android15-6.6
check "build-gki.sh --check refuses another kernel line's vermagic" \
	fails "$here/build-gki.sh" --check "$work/gki-line.o" android15-6.6
check "build-gki.sh --check refuses a wrong nonempty module version" \
	fails "$here/build-gki.sh" --check "$work/gki-wrongver.o" android15-6.6 "$gki_version"
check "build-gki.sh --check refuses a module without version metadata" \
	fails "$here/build-gki.sh" --check "$work/gki-nover.o" android15-6.6
check "build-gki.sh --check refuses a module without srcversion metadata" \
	fails "$here/build-gki.sh" --check "$work/gki-nosrcver.o" android15-6.6
check "build-gki.sh --check refuses non-hex srcversion metadata" \
	fails "$here/build-gki.sh" --check "$work/gki-badsrcver.o" android15-6.6
check "build-gki.sh --check refuses a KMI it knows no struct module size for" \
	fails "$here/build-gki.sh" --check "$work/gki-ok.o" android14-6.1

cat > "$work/version-guard.c" <<'EOF'
#include "kexec-into-auxos-version.h"
EOF
version_missing_rejected() {
	if cc -fsyntax-only -I"$here" "$work/version-guard.c" >"$work/version-missing.out" 2>&1; then
		return 1
	fi
	grep -qF "KEXEC_INTO_AUXOS_VERSION must be supplied by the module build" "$work/version-missing.out"
}
check "the module's compile guard rejects a missing version definition" version_missing_rejected
check "the module's compile guard accepts a supplied version" \
	cc -fsyntax-only -I"$here" -DKEXEC_INTO_AUXOS_VERSION=\"test\" "$work/version-guard.c"

# the tree is always the running kernel's: no option names another
check "-t is a usage error" sh -c \
	"KIA_TEST_LIVE_FDT='$work/base.dtb' \"\$0\" -n -t '$work/base.dtb' -c a \
		'$work/good' '$work/initramfs' >/dev/null 2>&1; [ \$? -eq 2 ]" "$loader"
check "-l is a usage error" sh -c \
	"KIA_TEST_LIVE_FDT='$work/base.dtb' \"\$0\" -n -l '$work/base.dtb' -c a \
		'$work/good' '$work/initramfs' >/dev/null 2>&1; [ \$? -eq 2 ]" "$loader"
for flag in debug debug= verbose verbose= nodebug nodebug=1 noverbose noverbose=0 \
	Nodebug nOdebug NOdebug Noverbose nOverbose NOverbose NOdebug=1 NOverbose=0; do
	check "the standalone loader rejects $flag" usage_error base good "qcom_ufs.readonly=1 $flag"
done
check "the standalone loader requires qcom_ufs.readonly=1" usage_error base good loglevel=6
check "the standalone loader rejects duplicate readonly tokens" \
	usage_error base good "qcom_ufs.readonly=1 qcom_ufs.readonly=1"
check "-r without -a auto is a usage error" sh -c \
	"KIA_TEST_LIVE_FDT='$work/base.dtb' \"\$0\" -n -m '$work/cma' -b none \
		-i '$work/iomem' -c a -r 64 '$work/good' '$work/initramfs' >/dev/null 2>&1; [ \$? -eq 2 ]" \
	"$loader"
check "-R with -r is a usage error" sh -c \
	"KIA_TEST_LIVE_FDT='$work/base.dtb' \"\$0\" -n -m '$work/cma' -b none \
		-i '$work/iomem' -c a -a auto -R -r 64 '$work/good' '$work/initramfs' >/dev/null 2>&1; [ \$? -eq 2 ]" \
	"$loader"
check "-a auto without -r or -R is a usage error" sh -c \
	"KIA_TEST_LIVE_FDT='$work/base.dtb' \"\$0\" -n -m '$work/cma' -b none \
		-i '$work/iomem' -c a -a auto '$work/good' '$work/initramfs' >/dev/null 2>&1; [ \$? -eq 2 ]" \
	"$loader"
check "loglevel above 6 is a usage error" usage_error base good \
	"qcom_ufs.readonly=1 console=tty0 loglevel=7"
check "an invalid loglevel is a usage error" usage_error base good "qcom_ufs.readonly=1 loglevel=-1"
check "loglevel 6 is accepted" run base good -c "auxos qcom_ufs.readonly=1 loglevel=6"
check "loglevel 6 reaches bootargs" has "bootargs  auxos qcom_ufs.readonly=1 loglevel=6"
cp "$work/base.dtb" "$work/short.dtb" && truncate -s 64 "$work/short.dtb"
check "a live tree shorter than its header says is refused" fails run short good
check "the short live tree is identified" has "not a valid FDT"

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
	rm -f "$work/$bad_wrap.dtb"
	check "standalone loader refuses overflowing image_size ($bad_wrap)" \
		fails run base "$bad_wrap" -o "$work/$bad_wrap.dtb"
	check "standalone loader writes no tree on overflow ($bad_wrap)" sh -c \
		"[ ! -e '$work/$bad_wrap.dtb' ]"
done

# r5-MF2: initrd limit/dtb underflow, ram_mb overflow, wrapped FDT & iomem ranges
check "standalone loader refuses initramfs limit underflow" fails run base good -f -e 0x0
check "standalone loader refuses dtb below 2 MB underflow" fails run base good -f -e 0x100000
check "standalone loader refuses -r ram_mb byte overflow" \
	fails run base good -a auto -r 0x1000000000000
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
check "standalone loader refuses wrapped FDT /memory range" fails run wrap-mem good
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
check "standalone loader refuses wrapped FDT /reserved-memory range" fails run wrap-rsv good
printf 'a0000000-bfffffff : System RAM\nffffffffffff0000-ffffffffffffffff : System RAM\n' \
	> "$work/iomem-wrap"
check "standalone loader refuses wrapped iomem UINT64_MAX end" \
	fails run base good -i "$work/iomem-wrap"
: > "$work/iomem-empty"
check "standalone loader refuses an iomem listing without System RAM" \
	fails run base good -i "$work/iomem-empty"
secure_buffer_count_is_stable() {
	local bufinfo="$work/bufinfo-one" rc
	printf '4096 secure\n' > "$bufinfo"
	if run base good -b "$bufinfo"; then
		rc=0
	else
		rc=$?
	fi
	[ "$rc" -ne 0 ] && grep -qF '1 secure-heap buffers are live' "$work/out"
}
check "standalone loader reports one secure-buffer scan" secure_buffer_count_is_stable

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
check "standalone loader refuses a root #address-cells over two" fails run bad-ac good
check "standalone loader refuses a root #size-cells over two" fails run bad-sc good
check "standalone loader refuses a partial reg cell pair" fails run bad-reglen good
check "standalone loader refuses a present-but-empty dynamic reg" fails run empty-reg good
check "standalone loader refuses an unterminated device_type" fails run bad-devtype good
check "standalone loader refuses an unterminated reserved-memory status" fails run bad-status good
check "standalone loader refuses reserved-memory cells over two" fails run bad-rmem-cells good
check "standalone loader refuses more than 512 memory ranges" fails run many-mem good
check "standalone loader refuses more than 512 memreserve entries" fails run many-rsv good
check "standalone loader refuses more than 512 reserved-memory ranges" fails run many-rmem good
check "standalone loader refuses more than 512 System RAM entries" \
	fails run base good -i "$work/iomem-many"
check "standalone loader refuses a gap reservation past the region table" \
	fails run gap-overflow good -i "$work/iomem-gap"

echo "host-test: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
