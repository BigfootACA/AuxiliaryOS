#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail

if (( $# != 3 )); then
	echo "usage: $0 AUX_BUILD WP4_ORACLE NEW_RUN_DIR" >&2
	exit 2
fi
build=$(realpath "$1")
oracle=$(realpath "$2")
run=$(realpath -m "$3")
qemu=${QEMU:-qemu-system-aarch64}
mkdir "$run"

cp --reflink=auto --sparse=always "$oracle/metadata.img" "$run/metadata.img"
cp --reflink=auto --sparse=always "$oracle/metadata.img" "$run/upgraded.img"
cp --reflink=auto --sparse=always "$oracle/userdata.img" "$run/userdata.img"
mkdir -p "$run/initrd/etc" "$run/initrd/keymint" "$run/marker/vold/metadata_encryption/key"
cp "$oracle/keymint-fixture.json" "$run/initrd/keymint/"
# Reuse the exact test KEK imported by WP4 from WP2.
python3 - "$oracle/dm-fake-hwkm.py" "$run/initrd/keymint/kek" <<'PY'
from pathlib import Path
import runpy
import sys

Path(sys.argv[2]).write_bytes(runpy.run_path(sys.argv[1])["KEK"])
PY
printf '1' >"$run/marker/vold/metadata_encryption/key/keymaster_key_blob_upgraded"
sload.f2fs -f "$run/marker" "$run/upgraded.img" >"$run/sload.log" 2>&1
(
	cd "$run/initrd"
	find . | LC_ALL=C sort | cpio --quiet -o -H newc
) >"$run/initrd.cpio"

boot() {
	local case_name=$1 metadata=$2 selector=$3
	local log="$run/$case_name.log"
	local opts="loglevel=6 usb_gadget_functions=adb kifs.root=/ kernel_only_test poweroff_after_test driver_selftest=$selector"
	if [[ $case_name == runtime ]]; then
		opts+=" keymint_version_cmdline_control=1 qcom_qtee.os_version=1 qcom_qtee.os_patch=2 qcom_qtee.vendor_patch=3"
	fi
	(
		printf 'HEAD=%s STATUS=%q\n' "$(git rev-parse HEAD)" "$(git status --porcelain)"
		date --iso-8601=seconds
		printf 'host=%s\n' "$(cat /etc/hostname)"
		"$qemu" --version | head -1
		timeout 180 "$qemu" -machine virt,virtualization=off -accel "${QEMU_ACCEL:-tcg}" \
			-cpu "${KEYMINT_QEMU_CPU:-cortex-a72}" -smp 2 -m 768 -nographic \
			-monitor none -no-reboot -nic none -kernel "$build/kernel.kern" \
			-initrd "$run/initrd.cpio" -append "$opts" \
			-drive "if=none,id=metadata,file=$metadata,format=raw,readonly=on" \
			-device virtio-blk-pci,drive=metadata,addr=0x2 \
			-drive "if=none,id=userdata,file=$run/userdata.img,format=raw,readonly=on" \
			-device virtio-blk-pci,drive=userdata,addr=0x3
	) >"$log" 2>&1
	grep -aq 'Powering off' "$log"
	if grep -aqE 'FAIL:|[1-9][0-9]* failed|WP1 oracle failed' "$log"; then
		grep -aE 'FAIL:|[1-9][0-9]* failed|WP1 oracle failed' "$log"
		return 1
	fi
}

boot runtime "$run/metadata.img" userdata-keymint-runtime,qcom-keymint,qcom-keymint-decrypt,userdata-keymint-oracle
grep -aE 'userdata KeyMint runtime self test: [1-9][0-9]* passed, 0 failed' "$run/runtime.log"
grep -aE 'Qualcomm KeyMint policy self test: [1-9][0-9]* passed, 0 failed' "$run/runtime.log"
grep -aE 'Qualcomm KeyMint decrypt self test: [1-9][0-9]* passed, 0 failed' "$run/runtime.log"
grep -aF 'H1_FAKE_HWKM_PASS:' "$run/runtime.log"
boot upgraded "$run/upgraded.img" userdata-keymint-upgraded
grep -aF 'WP1_ORACLE_UPGRADED:' "$run/upgraded.log"
