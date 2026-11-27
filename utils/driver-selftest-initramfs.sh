#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
source_status_before="$(git -C "$TOPDIR" status --porcelain=v1 --ignored \
	--untracked-files=all -- . ':(exclude)agents')"
output="$1"
case "$output" in
	/*);;
	*)output="$BUILD_DIR/$output";;
esac
output="$(realpath -m -- "$output")"
root="$(realpath -m -- "${output%.cpio}.dir")"
case "$output" in
	"$BUILD_DIR"/*);;
	*)echo "driver selftest output is outside O=: $output" >&2;exit 2;;
esac
case "$root" in
	"$BUILD_DIR"/*);;
	*)echo "driver selftest staging path is outside O=: $root" >&2;exit 2;;
esac
fixtures=(probe error fault hold runtime boot-exit-probe callback callback-fault conin-probe
	memory-growth-probe rtc protocol font-package-probe file-probe block-probe
	storage-passthru-probe watchdog-probe watchdog-cancel watchdog-bad-data load-source-probe
	load-source-fault nv-fault nv-spin nv-readonly nv-vector nv-foreign el2-context
	el1-bridge el1-spin el1-readonly-fault el1-foreign-fault el1-vector-fault
	vm-exit vm-spin vm-foreign vm-attributes vm-provider-exit vm-provider-flood vm-provider-bad
	dxe-probe dxe-fault ifr-variable-probe config-browser-probe form-browser-probe form-browser-callback-probe)
# FormBrowser probes require QMP input and run in the dedicated EFI suite.
targets=()
for fixture in "${fixtures[@]}";do
	targets+=("$BUILD_DIR/utils/efi-fixtures/$fixture.efi")
done
media_probe="$BUILD_DIR/tests/linux-static/media-buffers-probe"
cd "$TOPDIR"
env -u QEMU_CPU make O="$BUILD_DIR" ARCH=arm64 TEST_FIXTURES=1 TEST_PROVIDERS=1 \
	-j8 "$BUILD_DIR/kifs.manifest" "${targets[@]}" "$media_probe"
env -u QEMU_CPU O="$BUILD_DIR" bash utils/build-efi-hello-world.sh
source_status_after="$(git -C "$TOPDIR" status --porcelain=v1 --ignored \
	--untracked-files=all -- . ':(exclude)agents')"
if [ "$source_status_after" != "$source_status_before" ];then
	echo 'driver selftest fixtures changed the source tree' >&2
	diff -u <(printf '%s\n' "$source_status_before") \
		<(printf '%s\n' "$source_status_after") || true
	exit 1
fi
if [ -n "$(git -C "$TOPDIR" status --porcelain=v1 --untracked-files=all \
	-- . ':(exclude)agents')" ];then
	echo 'driver selftest fixtures left a dirty source tree' >&2
	git -C "$TOPDIR" status --short --untracked-files=all -- . ':(exclude)agents'
	exit 1
fi
if [ -d "$root" ];then
	find "$root" -type d -exec chmod u+rwx {} +
	find "$root" -type f -exec chmod u+rw {} +
fi
rm -rf -- "${root:?}"
mkdir -p "$root"
(cd "$root" && cpio -idmu --quiet <"$BUILD_DIR/test-initramfs.cpio")
find "$root" -type d -exec chmod u+rwx {} +
find "$root" -type f -exec chmod u+rw {} +
# KIFS creates writable-root aliases for immutable files. Remove any regular
# overlay at those paths so the aliases remain the selected image identity.
python3 "$TOPDIR/utils/test-driver-initramfs.py" --strip-tree \
	"$root" "$BUILD_DIR/kifs.manifest"
mkdir -p "$root/efi"
cp "${targets[@]}" "$root/efi/"
cp "$BUILD_DIR/edk2-hello/RELEASE_GCC5/AARCH64/HelloWorld.efi" "$root/efi/"
chmod 755 "$root/efi/"*.efi
mkdir -p "$root/usr/bin"
cp "$media_probe" "$root/usr/bin/linux-static-media-buffers"
chmod 755 "$root/usr/bin/linux-static-media-buffers"
mkdir -p "$root/qcom-power"
for source in "$TOPDIR"/utils/fixtures/qcom-power/*.dts;do
	name="${source##*/}"
	dtc -I dts -O dtb -o "$root/qcom-power/${name%.dts}.dtb" "$source"
done
# The DT fixtures are several megabytes and only the targeted USB run
# consumes them; keep them out of the memory-tight full-suite boot.
if [ -n "${USB_DT_FIXTURES:-}" ]&&[ -d "$BUILD_DIR/usb-fixtures" ];then
	mkdir -p "$root/usb-fixtures"
	cp -a "$BUILD_DIR/usb-fixtures/." "$root/usb-fixtures/"
fi
if [ "${QCOM_SERIAL_DT_FIXTURES:-0}" = 1 ];then
	serial_fixtures="$BUILD_DIR/kernel/tests/drivers/qcom-serial-fixtures/serial-fixtures.cpio"
	[ -s "$serial_fixtures" ]||{
		echo "missing Qualcomm serial DT fixtures: $serial_fixtures" >&2
		exit 1
	}
	(cd "$root" && cpio -idmu --quiet <"$serial_fixtures")
fi
if [ -n "${QCOM_PM_FIXTURE_DIR:-}" ];then
	fixture_dir="${QCOM_PM_FIXTURE_DIR%/}"
	if [ ! -r "$fixture_dir/expected.tsv" ]||
		! compgen -G "$fixture_dir/*.dtb" >/dev/null;then
		echo "missing Qualcomm PM fixtures in $fixture_dir" >&2
		exit 1
	fi
	mkdir -p "$root/fixtures/qcom-pm"
	cp "$fixture_dir"/*.dtb "$fixture_dir/expected.tsv" \
		"$fixture_dir/manifest.tsv" "$root/fixtures/qcom-pm/"
fi
pack(){
	(cd "$root" && find . -mindepth 1 | sort | cpio --create --quiet --owner=0:0 --format=newc) >"$1"
}
pack "$output"
python3 "$TOPDIR/utils/test-driver-initramfs.py" \
	"$output" "$BUILD_DIR/kifs.manifest"
# The disk images are large and unpack into RAM; only the vdisk boot gets them.
rm -f -- "${output%.cpio}.vdisk.cpio"
if [ "${VDISK_FIXTURES:-0}" = 1 ];then
	python3 "$TOPDIR/utils/vdisk-fixtures.py" "$root/vdisk-fixtures"
	pack "${output%.cpio}.vdisk.cpio"
fi
rm -rf "$root"
