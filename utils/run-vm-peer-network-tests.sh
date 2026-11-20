#!/bin/bash
#
# Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Dual-VM peer network stress over QEMU socket netdev:
#   1) AuxiliaryOS <-> AuxiliaryOS
#   2) Linux (Ubuntu cloud aarch64) <-> AuxiliaryOS
#
# Peer subnet: 10.99.0.1 (server) / 10.99.0.2 (client).

set -u

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-kvm}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
TOPDIR="$(realpath -m -- "$TOPDIR")"
BUILD_DIR="$(realpath -m -- "$BUILD_DIR")"
case "$BUILD_DIR" in
	"$TOPDIR"|"$TOPDIR"/*)
		echo "refusing to write VM peer test outputs into source tree: $BUILD_DIR" >&2
		exit 2
		;;
esac

QEMU="${QEMU:-qemu-system-aarch64}"
QEMU_MACHINE="${QEMU_MACHINE:-virt,virtualization=off}"
if [ -z "${QEMU_ACCEL+x}" ];then
	QEMU_ACCEL="$("$TOPDIR/utils/qemu-accel.sh" "$QEMU")"
fi
if [ -z "${QEMU_CPU+x}" ];then
	if [ "$QEMU_ACCEL" = kvm ];then QEMU_CPU=host;else QEMU_CPU=cortex-a710;fi
fi
GUEST_QEMU_CPU="$QEMU_CPU"
unset QEMU_CPU
QEMU_MEM="${QEMU_MEM:-1024M}"
QEMU_SMP="${QEMU_SMP:-4}"
UBUNTU_BASE="${UBUNTU_BASE:-/home/bigfoot/code/.embloader-ubuntu-vm/noble-server-cloudimg-arm64.img}"
AAVMF_CODE="${AAVMF_CODE:-/usr/share/AAVMF/AAVMF_CODE.fd}"
AAVMF_VARS_SRC="${AAVMF_VARS_SRC:-/usr/share/AAVMF/AAVMF_VARS.fd}"

PEER_DIR="$BUILD_DIR/vm-peer-net"
SOCKET_PORT="${SOCKET_PORT:-0}"
SKIP_BUILD=0
RUN_AUX_AUX=1
RUN_LINUX_AUX=1

usage(){
	cat <<EOF
Usage: $0 [OPTION]...

  --no-build       reuse existing kernel.kern / test-initramfs.cpio
  --aux-aux-only   only AuxiliaryOS <-> AuxiliaryOS
  --linux-aux-only only Linux VM <-> AuxiliaryOS
  -h, --help       show this help
EOF
}

while [ "$#" -gt 0 ];do
	case "$1" in
		--no-build)SKIP_BUILD=1;shift;;
		--aux-aux-only)RUN_LINUX_AUX=0;shift;;
		--linux-aux-only)RUN_AUX_AUX=0;shift;;
		-h|--help)usage;exit 0;;
		*)echo "unknown option: $1" >&2;usage >&2;exit 2;;
	esac
done

fail(){
	echo "FAIL: $*" >&2
	exit 1
}

command -v "$QEMU" >/dev/null 2>&1||fail "missing $QEMU"
command -v dtc >/dev/null 2>&1||fail "missing dtc"
command -v qemu-img >/dev/null 2>&1||fail "missing qemu-img"
command -v xorriso >/dev/null 2>&1||fail "missing xorriso"
command -v mkfs.ext4 >/dev/null 2>&1||fail "missing mkfs.ext4"
[ "$QEMU_ACCEL" = kvm ]||fail "peer stress requires KVM (QEMU_ACCEL=$QEMU_ACCEL)"

if [ "$SKIP_BUILD" = 0 ];then
	BUILD_JOBS="$(nproc)"
	case "$BUILD_JOBS" in
		''|*[!0-9]*)BUILD_JOBS=1;;
	esac
	[ "$BUILD_JOBS" -ge 1 ]||BUILD_JOBS=1
	[ "$BUILD_JOBS" -le 8 ]||BUILD_JOBS=8
	env -u QEMU_CPU make -C "$TOPDIR" O="$BUILD_DIR" ARCH=arm64 LTO=0 -j"$BUILD_JOBS" \
		kernel.kern test-initramfs.cpio||fail "build failed"
fi
[ -s "$BUILD_DIR/kernel.kern" ]||fail "missing $BUILD_DIR/kernel.kern"
[ -s "$BUILD_DIR/test-initramfs.cpio" ]||fail "missing $BUILD_DIR/test-initramfs.cpio"

mkdir -p "$PEER_DIR"||fail "cannot create $PEER_DIR"

pick_port(){
	python3 - <<'PY'
import socket
s=socket.socket()
s.bind(("127.0.0.1",0))
print(s.getsockname()[1])
s.close()
PY
}

if [ "$SOCKET_PORT" = 0 ];then
	SOCKET_PORT="$(pick_port)"||fail "cannot allocate socket port"
fi

AUX_COMMON=(
	-machine "$QEMU_MACHINE" -accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU"
	-smp "$QEMU_SMP" -m "$QEMU_MEM" -display none -no-reboot
	-device virtio-rng-pci
)

stop_pid(){
	local pid="$1"
	[ -n "$pid" ]||return 0
	if kill "$pid" >/dev/null 2>&1;then
		(
			sleep 2
			kill -KILL "$pid" >/dev/null 2>&1||true
		)&
		local watchdog=$!
		wait "$pid" 2>/dev/null||true
		kill "$watchdog" >/dev/null 2>&1||true
		wait "$watchdog" 2>/dev/null||true
	else
		wait "$pid" 2>/dev/null||true
	fi
}

wait_linux_peer_server(){
	local log="$1" pid="$2"
	local i
	for ((i=0;i<600;i++));do
		if [ -n "$pid" ]&&! kill -0 "$pid" 2>/dev/null;then
			fail "Linux peer server exited before becoming ready"
		fi
		if grep -aqE '^linux peer server ready[[:space:]]*$' "$log" 2>/dev/null;then
			return 0
		fi
		if strings "$log" 2>/dev/null|grep -qE 'linux peer server ready';then
			return 0
		fi
		if strings "$log" 2>/dev/null|grep -qE 'Cloud-init v.* finished';then
			sleep 15
			return 0
		fi
		sleep 1
	done
	fail "Linux peer server timed out waiting for cloud-init/iperf3 readiness"
}

wait_marker(){
	local log="$1" marker="$2" label="$3" seconds="$4" pid="${5:-}"
	local i
	for ((i=0;i<seconds;i++));do
		if [ -n "$pid" ]&&! kill -0 "$pid" 2>/dev/null;then
			fail "$label exited before marker: $marker"
		fi
		if grep -aqE "$marker" "$log" 2>/dev/null;then
			return 0
		fi
		sleep 1
	done
	fail "$label timed out waiting for: $marker"
}

check_client_log(){
	local log="$1" label="$2"
	grep -aqE '^network peer client stress passed[[:space:]]*$' "$log"||
		fail "$label missing peer client stress passed"
	grep -aqE '^network peer iperf3 single-stream passed[[:space:]]*$' "$log"||
		fail "$label missing single-stream pass"
	grep -aqE '^network peer iperf3 multi-stream passed[[:space:]]*$' "$log"||
		fail "$label missing multi-stream pass"
	grep -aqE '^network peer iperf3 mass-512 passed[[:space:]]*$' "$log"||
		fail "$label missing mass-512 pass"
	grep -aq 'userspace init exited with 0' "$log"||
		fail "$label client init did not exit 0"
	if grep -aqE 'PANIC|Unhandled CPU Exception|recursive exception|unclaimed irq' "$log";then
		fail "$label kernel failure in serial log"
	fi
}

run_aux_aux(){
	local port="$1"
	local server_log="$PEER_DIR/aux-aux-server.log"
	local client_log="$PEER_DIR/aux-aux-client.log"
	local server_qemu="$PEER_DIR/aux-aux-server-qemu.log"
	local client_qemu="$PEER_DIR/aux-aux-client-qemu.log"
	local dtb="$PEER_DIR/aux-aux.dtb"
	local server_pid client_pid status

	: >"$server_log"
	: >"$client_log"
	: >"$server_qemu"
	: >"$client_qemu"

	"$QEMU" "${AUX_COMMON[@]}" \
		-netdev "socket,id=peer,listen=127.0.0.1:$port" \
		-device virtio-net-pci,netdev=peer,mac=52:54:00:99:00:01 \
		-machine dumpdtb="$dtb" >/dev/null 2>&1||
		fail "cannot dump AuxOS-AuxOS device tree"
	dtc -I dtb -O dtb -o "$dtb" "$dtb" 2>/dev/null||
		fail "cannot normalize AuxOS-AuxOS device tree"

	timeout 420s "$QEMU" "${AUX_COMMON[@]}" \
		-dtb "$dtb" \
		-kernel "$BUILD_DIR/kernel.kern" \
		-initrd "$BUILD_DIR/test-initramfs.cpio" \
		-append "loglevel=6 network_peer_server" \
		-netdev "socket,id=peer,listen=127.0.0.1:$port" \
		-device virtio-net-pci,netdev=peer,mac=52:54:00:99:00:01 \
		-serial "file:$server_log" >"$server_qemu" 2>&1&
	server_pid=$!

	wait_marker "$server_log" '^network peer server ready[[:space:]]*$' \
		"AuxOS peer server" 90 "$server_pid"

	timeout 420s "$QEMU" "${AUX_COMMON[@]}" \
		-dtb "$dtb" \
		-kernel "$BUILD_DIR/kernel.kern" \
		-initrd "$BUILD_DIR/test-initramfs.cpio" \
		-append "loglevel=6 network_peer_client" \
		-netdev "socket,id=peer,connect=127.0.0.1:$port" \
		-device virtio-net-pci,netdev=peer,mac=52:54:00:99:00:02 \
		-serial "file:$client_log" >"$client_qemu" 2>&1
	status=$?
	stop_pid "$server_pid"
	case "$status" in
		0);;
		124)fail "AuxOS-AuxOS client timed out";;
		*)fail "AuxOS-AuxOS client exited with $status";;
	esac
	check_client_log "$client_log" "AuxOS-AuxOS"
	echo "PASS: AuxiliaryOS VM <-> AuxiliaryOS VM peer stress (socket port $port)"
}

prepare_linux_iperf_bundle(){
	local root="$PEER_DIR/linux-iperf-root"
	rm -rf "$root"
	mkdir -p "$root/usr/bin" "$root/usr/lib"||fail "cannot create iperf bundle root"
	command -v iperf3 >/dev/null 2>&1||fail "missing host iperf3 to inject into Linux VM"
	cp "$(command -v iperf3)" "$root/usr/bin/iperf3"||fail "cannot copy host iperf3"
	python3 - "$root" <<'PY'||fail "cannot collect iperf3 shared libraries"
import os, shutil, subprocess, sys
root = sys.argv[1]
libdir = os.path.join(root, "usr/lib")
os.makedirs(libdir, exist_ok=True)
allow = {"libiperf.so.0", "libsctp.so.1"}
try:
	out = subprocess.check_output(["ldd", os.path.join(root, "usr/bin/iperf3")], text=True)
except subprocess.CalledProcessError as error:
	out = error.output or ""
for line in out.splitlines():
	line = line.strip()
	dest = None
	if "=>" in line:
		dest = line.split("=>")[1].strip().split()[0]
	elif line.startswith("/") and ".so" in line:
		dest = line.split()[0]
	if not dest or not dest.startswith("/") or not os.path.isfile(dest):
		continue
	name = os.path.basename(dest)
	if name not in allow:
		continue
	shutil.copy2(dest, os.path.join(libdir, name))
PY
	echo "$root"
}

prepare_linux_iperf_ext4(){
	local root="$PEER_DIR/linux-iperf-root"
	local image="$PEER_DIR/linux-iperf.ext4"
	local bin="$root/usr/bin/iperf3"
	local libiperf="$root/usr/lib/libiperf.so.0"
	local libsctp="$root/usr/lib/libsctp.so.1"
	prepare_linux_iperf_bundle >/dev/null||fail "cannot prepare Linux iperf bundle"
	[ -f "$bin" ]||fail "Linux iperf bundle missing iperf3 binary"
	rm -f "$image"
	dd if=/dev/zero of="$image" bs=1M count=32 status=none||fail "cannot allocate iperf ext4 image"
	mkfs.ext4 -F "$image" >/dev/null 2>&1||fail "cannot format iperf ext4 image"
	debugfs -w "$image" <<EOF >/dev/null 2>&1||fail "cannot populate iperf ext4 image"
mkdir usr
mkdir usr/bin
mkdir usr/lib
write $bin usr/bin/iperf3
write $libiperf usr/lib/libiperf.so.0
$( [ -f "$libsctp" ] && echo "write $libsctp usr/lib/libsctp.so.1" )
set_inode_field usr/bin/iperf3 mode 0100755
quit
EOF
	echo "$image"
}

prepare_linux_seed(){
	local seed_dir="$PEER_DIR/linux-seed"
	local seed_iso="$PEER_DIR/linux-seed.iso"
	rm -rf "$seed_dir"
	mkdir -p "$seed_dir"||fail "cannot create linux seed dir"
	cat >"$seed_dir/meta-data" <<EOF
instance-id: auxos-peer-linux-$(date +%s)
local-hostname: linux-peer
EOF
	cat >"$seed_dir/user-data" <<'EOF'
#cloud-config
password: ubuntu
chpasswd: {expire: false}
ssh_pwauth: true
package_update: false
package_upgrade: false
runcmd:
  - |
    set -e
    mkdir -p /mnt/iperfimg /opt/peer-iperf
    for dev in /dev/vd? /dev/vd??; do
      [ -b "$dev" ] || continue
      TYPE="$(blkid -o value -s TYPE "$dev" 2>/dev/null || true)"
      [ "$TYPE" = ext4 ] || continue
      mount -o ro "$dev" /mnt/iperfimg 2>/dev/null || continue
      if [ -x /mnt/iperfimg/usr/bin/iperf3 ]; then
        cp -a /mnt/iperfimg/usr /opt/peer-iperf/
        umount /mnt/iperfimg || true
        break
      fi
      umount /mnt/iperfimg || true
    done
    test -x /opt/peer-iperf/usr/bin/iperf3
    export LD_LIBRARY_PATH=/opt/peer-iperf/usr/lib
    export PATH=/opt/peer-iperf/usr/bin:$PATH
    for i in $(seq 1 90); do
      IFACE="$(ip -o link show | awk -F': ' '$2 ~ /^(eth|en|peer)/{print $2; exit}')"
      [ -n "$IFACE" ] && break
      sleep 1
    done
    test -n "$IFACE"
    ip link set "$IFACE" up
    ip addr flush dev "$IFACE" || true
    ip addr add 10.99.0.1/24 dev "$IFACE" || true
    for p in 5201 5202 5203 5204; do
      /opt/peer-iperf/usr/bin/iperf3 -s -p "$p" --forceflush >/tmp/iperf-s$p.log 2>&1 &
    done
    sleep 1
    echo 'linux peer server ready' >/dev/console
    echo 'linux peer server ready'
EOF
	cat >"$seed_dir/network-config" <<'EOF'
version: 2
ethernets:
  peer0:
    match:
      macaddress: "52:54:00:99:01:01"
    set-name: peer0
    dhcp4: false
    addresses: [10.99.0.1/24]
EOF
	xorriso -as mkisofs -output "$seed_iso" -volid cidata -joliet -rock \
		"$seed_dir/user-data" "$seed_dir/meta-data" "$seed_dir/network-config" \
		>/dev/null 2>&1||fail "cannot build linux cloud-init seed iso"
	echo "$seed_iso"
}

run_linux_aux(){
	local port="$1"
	local server_log="$PEER_DIR/linux-aux-server.log"
	local client_log="$PEER_DIR/linux-aux-client.log"
	local server_qemu="$PEER_DIR/linux-aux-server-qemu.log"
	local client_qemu="$PEER_DIR/linux-aux-client-qemu.log"
	local dtb="$PEER_DIR/linux-aux-client.dtb"
	local disk="$PEER_DIR/linux-peer.qcow2"
	local vars="$PEER_DIR/AAVMF_VARS.fd"
	local iperf_image="$PEER_DIR/linux-iperf.ext4"
	local seed_iso server_pid status

	[ -s "$UBUNTU_BASE" ]||fail "missing Ubuntu image: $UBUNTU_BASE"
	[ -s "$AAVMF_CODE" ]||fail "missing AAVMF code: $AAVMF_CODE"
	[ -s "$AAVMF_VARS_SRC" ]||fail "missing AAVMF vars: $AAVMF_VARS_SRC"
	prepare_linux_iperf_ext4 >/dev/null||fail "cannot prepare Linux iperf ext4 disk"
	[ -s "$iperf_image" ]||fail "Linux iperf ext4 disk is missing"

	: >"$server_log"
	: >"$client_log"
	: >"$server_qemu"
	: >"$client_qemu"

	rm -f "$disk"
	qemu-img create -f qcow2 -F qcow2 -b "$UBUNTU_BASE" "$disk" >/dev/null||
		fail "cannot create Ubuntu overlay"
	cp -f "$AAVMF_VARS_SRC" "$vars"||fail "cannot copy AAVMF vars"
	seed_iso="$(prepare_linux_seed)"

	# Linux server: UEFI Ubuntu with a single peer NIC on the socket fabric.
	timeout 900s "$QEMU" \
		-machine virt,virtualization=off -accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU" \
		-smp 2 -m 2048M -display none -no-reboot \
		-drive if=pflash,format=raw,readonly=on,file="$AAVMF_CODE" \
		-drive if=pflash,format=raw,file="$vars" \
		-drive if=virtio,format=qcow2,file="$disk" \
		-drive if=virtio,format=raw,media=cdrom,file="$seed_iso" \
		-drive if=none,id=iperfimg,format=raw,file="$iperf_image" \
		-device virtio-blk-pci,drive=iperfimg \
		-boot order=c,menu=off \
		-netdev "socket,id=peer,listen=127.0.0.1:$port" \
		-device virtio-net-pci,netdev=peer,mac=52:54:00:99:01:01 \
		-serial "file:$server_log" >"$server_qemu" 2>&1&
	server_pid=$!

	wait_linux_peer_server "$server_log" "$server_pid"

	"$QEMU" "${AUX_COMMON[@]}" \
		-netdev "socket,id=peer,connect=127.0.0.1:$port" \
		-device virtio-net-pci,netdev=peer,mac=52:54:00:99:01:02 \
		-machine dumpdtb="$dtb" >/dev/null 2>&1||
		fail "cannot dump Linux-AuxOS client device tree"
	dtc -I dtb -O dtb -o "$dtb" "$dtb" 2>/dev/null||
		fail "cannot normalize Linux-AuxOS client device tree"

	timeout 420s "$QEMU" "${AUX_COMMON[@]}" \
		-dtb "$dtb" \
		-kernel "$BUILD_DIR/kernel.kern" \
		-initrd "$BUILD_DIR/test-initramfs.cpio" \
		-append "loglevel=6 network_peer_client" \
		-netdev "socket,id=peer,connect=127.0.0.1:$port" \
		-device virtio-net-pci,netdev=peer,mac=52:54:00:99:01:02 \
		-serial "file:$client_log" >"$client_qemu" 2>&1
	status=$?
	stop_pid "$server_pid"
	case "$status" in
		0);;
		124)fail "Linux-AuxOS client timed out";;
		*)fail "Linux-AuxOS client exited with $status";;
	esac
	check_client_log "$client_log" "Linux-AuxOS"
	echo "PASS: Linux VM <-> AuxiliaryOS VM peer stress (socket port $port)"
}

PASSED=0
if [ "$RUN_AUX_AUX" = 1 ];then
	run_aux_aux "$SOCKET_PORT"
	PASSED=$((PASSED+1))
	SOCKET_PORT="$(pick_port)"||fail "cannot allocate second socket port"
fi
if [ "$RUN_LINUX_AUX" = 1 ];then
	run_linux_aux "$SOCKET_PORT"
	PASSED=$((PASSED+1))
fi
echo "PASS: VM peer network matrix ($PASSED combination(s))"
