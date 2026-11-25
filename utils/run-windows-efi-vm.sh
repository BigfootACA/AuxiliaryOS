#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR"
BUILD_DIR="$(cd "${O:?O must name the session build tree}" && pwd)"
RUN_ROOT="$(cd "${WINDOWS_VM_RUN_ROOT:-$BUILD_DIR}" && pwd)"
WINDOWS_ISO="${WINDOWS_ISO:?WINDOWS_ISO must name ARM64 WinPE media}"
WINDOWS_VERSION="${WINDOWS_VERSION:?WINDOWS_VERSION must match ver in WinPE}"
WINDOWS_IMAGE_INDEX="${WINDOWS_IMAGE_INDEX:-1}"
QEMU="${QEMU:-qemu-system-aarch64}"
CPU="${CPU:-cortex-a710}"
timeout="${WINDOWS_VM_TIMEOUT:-3600}"
[[ "$WINDOWS_VERSION" =~ ^[0-9]+(\.[0-9]+){2,3}$ ]]
test -s "$WINDOWS_ISO"
test -s "$BUILD_DIR/kernel.kern"
test -s "$BUILD_DIR/test-initramfs.cpio"
for tool in 7z wimlib-imagex sfdisk mformat mcopy dtc gdb python3 "$QEMU";do command -v "$tool" >/dev/null;done
LOGDIR="$(mktemp -d "$RUN_ROOT/windows-efi-vm.XXXXXX")"
printf 'WinPE EFI VM logs: %s\n' "$LOGDIR"
mkdir -p "$LOGDIR/media/efi"
7z x -tUdf "-o$LOGDIR/media/efi" "$WINDOWS_ISO" 'efi/*' 'boot/*' bootmgr.efi sources/boot.wim >"$LOGDIR/extract.log"
wim="$LOGDIR/media/efi/sources/boot.wim"
for path in efi/boot/bootaa64.efi efi/microsoft/boot/bcd boot/boot.sdi sources/boot.wim;do
	test -s "$LOGDIR/media/efi/$path"
done
chmod 755 "$LOGDIR/media/efi/efi/boot/bootaa64.efi"

token="$(python3 -c 'import uuid; print(uuid.uuid4().hex)')"
probe_image="p${token:0:10}.exe"
printf '%s\r\n' '[LaunchApps]' \
	'%SYSTEMROOT%\System32\cmd.exe, /D /C %SYSTEMROOT%\System32\AuxVmProbe.cmd' >"$LOGDIR/winpeshl.ini"
printf '%s\r\n' '@echo off' 'wpeinit' "ver | findstr /l /c:\" $WINDOWS_VERSION]\" >nul" \
	'if errorlevel 1 exit /b 1' "copy /y \"%SYSTEMROOT%\System32\cmd.exe\" X:\\$probe_image >nul || exit /b 1" \
	"X:\\$probe_image /D /C \"ping -n 90 127.0.0.1 >nul && wpeutil shutdown\"" >"$LOGDIR/AuxVmProbe.cmd"
wimlib-imagex update "$wim" "$WINDOWS_IMAGE_INDEX" >"$LOGDIR/wim-update.log" <<EOF
add "$LOGDIR/winpeshl.ini" /Windows/System32/winpeshl.ini
add "$LOGDIR/AuxVmProbe.cmd" /Windows/System32/AuxVmProbe.cmd
EOF
sha256sum "$WINDOWS_ISO" "$wim" "$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio" >"$LOGDIR/artifacts.sha256"
source utils/efi-linux/gpt-esp.sh
mib=$(( ($(du -sb "$LOGDIR/media/efi" | cut -f1) + 1048575) / 1048576 + 64 ))
uuid="${token:0:8}-${token:8:4}-${token:12:4}-${token:16:4}-${token:20}"
make_gpt_esp "$LOGDIR/boot.img" "$mib" "$uuid" "$LOGDIR/media/efi"
sha256sum "$LOGDIR/boot.img" >>"$LOGDIR/artifacts.sha256"
rm -r -- "$LOGDIR/media"

machine=(-machine virt,virtualization=on,gic-version=3,its=off -accel tcg -cpu "$CPU" -smp 4 -m 6144M
	-display none -monitor none -nic none -no-reboot
	-drive "if=none,id=boot,format=raw,file=$LOGDIR/boot.img,readonly=on" -device virtio-blk-device,drive=boot)
"$QEMU" "${machine[@]}" -machine "dumpdtb=$LOGDIR/host.dtb" >"$LOGDIR/dtb.log" 2>&1
dtc -I dtb -O dtb -o "$LOGDIR/host.dtb" "$LOGDIR/host.dtb" 2>"$LOGDIR/dtc.log"
python3 utils/efi-windows/vm_console.py --log "$LOGDIR/serial.log" --gdb-socket "$LOGDIR/gdb.sock" --token "$token" --timeout "$timeout" -- \
	"$QEMU" "${machine[@]}" -dtb "$LOGDIR/host.dtb" -kernel "$BUILD_DIR/kernel.kern" -initrd "$BUILD_DIR/test-initramfs.cpio" \
	-append 'loglevel=6 usb_gadget_functions=adb' -serial stdio -gdb "unix:$LOGDIR/gdb.sock,server=on,wait=off"
