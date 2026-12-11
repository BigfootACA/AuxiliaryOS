#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Host checks for auxkexec-load's planning: run it in dry-run mode on a
# fixture tree, /proc/iomem listing and CMA debugfs directory laid out like
# a handheld's, and check what it places, reserves, refuses and writes.
#   tests/host-test.sh [LOADER]   (default: build auxkexec-load-host here)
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
	loader=$work/auxkexec-load-host
	cc -O2 -Wall -I"$fdt" -I"$here" -o "$loader" "$here/auxkexec-load.c" \
		"$fdt"/fdt.c "$fdt"/fdt_ro.c "$fdt"/fdt_rw.c "$fdt"/fdt_wip.c \
		"$fdt"/fdt_strerror.c "$fdt"/fdt_addresses.c || exit 1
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
	"$loader" -n -t "$work/$t.dtb" -l "$work/$t.dtb" -m "$work/cma" -b none \
		-i "$work/iomem" -o "$work/out.dtb" -c auxos "$@" \
		"$work/$i" "$work/initramfs" >"$work/out" 2>&1
}
has() { grep -qF -- "$1" "$work/out"; }
fails() { ! "$@"; }
prop() { fdtget "$@" "$work/out.dtb" 2>/dev/null; }

image good 0 0x400000 0x2 0
tree base ""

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

check "nothing logs from the memory scan to the jump" python3 "$here/tests/no-log-window.py" "$here/auxkexec.c"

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

# -a auto: the module places all three when arming; a dry run only sizes them
check "-a auto plans without addresses" run base good -a auto
check "-a auto leaves placement to the module" has "placement: by the module when arming"

# fail closed on placements the loader cannot know
tree plain "dyn_plain { size = <0x0 0x100000>; };"
check "an unplaced plain dynamic node is refused" sh -c "! '$loader' -n -t '$work/plain.dtb' -l '$work/plain.dtb' -m '$work/cma' -b none -i '$work/iomem' -c auxos '$work/good' '$work/initramfs' >'$work/out' 2>&1"
check "the refusal names the node" has "dyn_plain has no known placement"
check "a CMA pool without its debugfs entry is refused" sh -c "! '$loader' -n -t '$work/base.dtb' -l '$work/base.dtb' -m none -b none -i '$work/iomem' -c auxos '$work/good' '$work/initramfs' >'$work/out' 2>&1 && grep -qF 'linux,cma has no known placement' '$work/out'"

# the Image header, field by field
image big 0 0x400000 0x3 0
image nosize 0 0 0x2 0
image res2 0 0x400000 0x2 1
image short 0 0x1000 0x2 0
image pages64k 0 0x400000 0x6 0
image flagbits 0 0x400000 0x12 0
image offset 0x80000 0x400000 0x2 0
for bad in big nosize res2 short pages64k flagbits; do
	check "Image header '$bad' is refused" sh -c "! \"\$0\" -n -t '$work/base.dtb' -l '$work/base.dtb' -m '$work/cma' -b none -i '$work/iomem' -c a '$work/$bad' '$work/initramfs'" "$loader"
done
check "text_offset 0 at a non-2 MB base is refused" sh -c "! \"\$0\" -n -t '$work/base.dtb' -l '$work/base.dtb' -m '$work/cma' -b none -i '$work/iomem' -c a -a 0xa8080000 '$work/good' '$work/initramfs'" "$loader"
check "text_offset 0x80000 at 0xa8080000 is planned" run base offset -a 0xa8080000
check "-a auto refuses a nonzero text_offset" fails run base offset -a auto
check "-a auto names the text_offset rule" has "needs text_offset 0"

# the loader's own range check, and -f leaving it to the module
check "an Image over a reserved carve-out is refused" sh -c "! \"\$0\" -n -t '$work/base.dtb' -l '$work/base.dtb' -m '$work/cma' -b none -i '$work/iomem' -c a -a 0xb0000000 '$work/good' '$work/initramfs'" "$loader"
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
assert get(dtb, "/chosen", "auxiliaryos,hotplug-memory") is None and get(dtb, "/chosen", "auxiliaryos,hotplug-bitmap") is None, "no hotplug list or bitmap"
EOF
check "-R tree: /memory kept, marker and the unusable-memory bitmap room" python3 "$work/fullmem.py" "$work/out" "$work/out.dtb" "$work/base.dtb"
check "-R with -a auto leaves the placement to the module" run base good -a auto -R

echo "host-test: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
