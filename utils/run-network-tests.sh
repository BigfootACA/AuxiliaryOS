#!/bin/bash
#
# Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
#
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Focused end-to-end network tests using QEMU's user-mode network. The guest
# configures eth0, resolves the 10.0.2.2 gateway, and exercises ICMP, UDP, and
# TCP before powering itself off. Generated artifacts stay in the build tree.

set -u

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-aarch64}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
TOPDIR="$(realpath -m -- "$TOPDIR")"
BUILD_DIR="$(realpath -m -- "$BUILD_DIR")"
case "$BUILD_DIR" in
	"$TOPDIR"|"$TOPDIR"/*)
		echo "refusing to write network test outputs into source tree: $BUILD_DIR" >&2
		exit 2
		;;
esac

usage(){
	cat <<EOF
Usage: $0 [OPTION]...

Run the QEMU user-network ARP, ICMP, UDP, and TCP test with a selected device.
With no options, test virtio-net-pci to preserve the original behavior.

  -d, --device DEVICE  test one device (default: virtio)
      --all            test every known device supported by this QEMU
      --list           list device aliases, QEMU models, and availability
      --no-build       reuse an existing ARM64 kernel and initramfs
      --stress         run the long virtio TCP/UDP iperf3 stress workload
                       (single-stream, 16-stream, bidir, 512-stream, UDP)
  -h, --help           display this help and exit

DEVICE is one of: virtio, virtio-mmio, e1000, e1000-82544gc,
e1000-82545em, e1000e, igb, e100, e100-i82550, e100-i82551,
e100-i82557a, e100-i82557b, e100-i82557c, e100-i82558a, e100-i82558b,
e100-i82559a, e100-i82559b, e100-i82559c, e100-i82559er, e100-i82562,
e100-i82801, pcnet, ne2k, tulip, vmxnet3, rtl8139, r8169.
QEMU_SMP may select 1 to 4 guest CPUs. QEMU, QEMU_MACHINE, QEMU_ACCEL,
QEMU_CPU, and O retain their existing environment-variable behavior.
EOF
}

device_model(){
	case "$1" in
		virtio)echo virtio-net-pci;;
	virtio-mmio)echo virtio-net-device;;
		e1000)echo e1000;;
		e1000-82544gc)echo e1000-82544gc;;
		e1000-82545em)echo e1000-82545em;;
		e1000e)echo e1000e;;
		igb)echo igb;;
		e100)echo i82559er;;
		e100-i82550)echo i82550;;
		e100-i82551)echo i82551;;
		e100-i82557a)echo i82557a;;
		e100-i82557b)echo i82557b;;
		e100-i82557c)echo i82557c;;
		e100-i82558a)echo i82558a;;
		e100-i82558b)echo i82558b;;
		e100-i82559a)echo i82559a;;
		e100-i82559b)echo i82559b;;
		e100-i82559c)echo i82559c;;
		e100-i82559er)echo i82559er;;
		e100-i82562)echo i82562;;
		e100-i82801)echo i82801;;
		pcnet)echo pcnet;;
		ne2k)echo ne2k_pci;;
		tulip)echo tulip;;
		vmxnet3)echo vmxnet3;;
		rtl8139)echo rtl8139;;
		r8169)echo rtl8169;;
		*)return 1;;
	esac
}

ALL_DEVICES=(
	virtio virtio-mmio e1000 e1000-82544gc e1000-82545em e1000e igb
	e100 e100-i82550 e100-i82551 e100-i82557a e100-i82557b e100-i82557c
	e100-i82558a e100-i82558b e100-i82559a e100-i82559b e100-i82559c
	e100-i82559er e100-i82562 e100-i82801 pcnet ne2k tulip vmxnet3 rtl8139 r8169
)
SELECTED_DEVICE=virtio
SELECT_MODE=single
SELECTION_SET=0
SKIP_BUILD=0
STRESS=0
while [ "$#" -gt 0 ];do
	case "$1" in
		-d|--device)
			[ "$#" -ge 2 ]||{ echo "missing argument for $1" >&2;usage >&2;exit 2; }
			[ "$SELECTION_SET" = 0 ]||{ echo "only one of --device and --all may be used" >&2;exit 2; }
			SELECTED_DEVICE="$2"
			SELECT_MODE=single
			SELECTION_SET=1
			shift 2
			;;
		--device=*)
			[ "$SELECTION_SET" = 0 ]||{ echo "only one of --device and --all may be used" >&2;exit 2; }
			SELECTED_DEVICE="${1#*=}"
			SELECT_MODE=single
			SELECTION_SET=1
			shift
			;;
		--all)
			[ "$SELECTION_SET" = 0 ]||{ echo "only one of --device and --all may be used" >&2;exit 2; }
			SELECT_MODE=all
			SELECTION_SET=1
			shift
			;;
		--list)
			[ "$SELECTION_SET" = 0 ]||{ echo "--list cannot be combined with --device or --all" >&2;exit 2; }
			SELECT_MODE=list
			SELECTION_SET=1
			shift
			;;
		--no-build)
			SKIP_BUILD=1
			shift
			;;
		--stress)
			STRESS=1
			shift
			;;
		-h|--help)
			usage
			exit 0
			;;
		--)
			shift
			[ "$#" = 0 ]||{ echo "unexpected argument: $1" >&2;usage >&2;exit 2; }
			;;
		-*)
			echo "unknown option: $1" >&2
			usage >&2
			exit 2
			;;
		*)
			echo "unexpected argument: $1" >&2
			usage >&2
			exit 2
			;;
	esac
done

if [ "$STRESS" = 1 ]&&[ "$SELECT_MODE" = all ];then
	echo "--stress cannot be combined with --all" >&2
	exit 2
fi

if [ "$SELECT_MODE" = single ]&&! device_model "$SELECTED_DEVICE" >/dev/null;then
	echo "unknown network device: $SELECTED_DEVICE" >&2
	usage >&2
	exit 2
fi

QEMU="${QEMU:-qemu-system-aarch64}"
QEMU_MACHINE="${QEMU_MACHINE:-virt,virtualization=off}"
if [ -z "${QEMU_SMP+x}" ];then
	if [ "$STRESS" = 1 ];then QEMU_SMP=4;else QEMU_SMP=1;fi
fi
case "$QEMU_SMP" in
	''|*[!0-9]*)echo "invalid QEMU_SMP value: $QEMU_SMP (expected 1 to 4)" >&2;exit 2;;
esac
if [ "$QEMU_SMP" -lt 1 ]||[ "$QEMU_SMP" -gt 4 ];then
	echo "invalid QEMU_SMP value: $QEMU_SMP (expected 1 to 4)" >&2
	exit 2
fi

LOG=""
ECHO_LOG=""
HTTP_LOG=""
IPERF_LOG=""
IPERF_AUTH_LOG=""
QEMU_LOG=""
fail(){
	echo "FAIL: $*" >&2
	[ -n "$LOG" ]&&[ -f "$LOG" ]&&tail -40 "$LOG" >&2
	if [ -n "$QEMU_LOG" ]&&[ -f "$QEMU_LOG" ];then
		echo "QEMU diagnostics:" >&2
		tail -40 "$QEMU_LOG" >&2
	fi
	if [ -n "$ECHO_LOG" ]&&[ -f "$ECHO_LOG" ];then
		echo "network echo server diagnostics:" >&2
		tail -40 "$ECHO_LOG" >&2
	fi
	if [ -n "$HTTP_LOG" ]&&[ -f "$HTTP_LOG" ];then
		echo "network HTTP server diagnostics:" >&2
		tail -40 "$HTTP_LOG" >&2
	fi
	if [ -n "$IPERF_LOG" ]&&[ -f "$IPERF_LOG" ];then
		echo "iperf3 server diagnostics:" >&2
		tail -40 "$IPERF_LOG" >&2
	fi
	if [ -n "$IPERF_AUTH_LOG" ]&&[ -f "$IPERF_AUTH_LOG" ];then
		echo "authenticated iperf3 server diagnostics:" >&2
		tail -40 "$IPERF_AUTH_LOG" >&2
	fi
	exit 1
}

command -v "$QEMU" >/dev/null 2>&1||fail "missing $QEMU"
QEMU_DEVICE_HELP="$("$QEMU" -device help 2>&1)"||
	fail "cannot query QEMU network device models"

qemu_has_model(){
	local model="$1"
	printf '%s\n' "$QEMU_DEVICE_HELP"|grep -Fq "name \"$model\","
}

qemu_has_model virtio-rng-pci||
	fail "QEMU model virtio-rng-pci is required for getrandom and TLS tests"

if [ "$SELECT_MODE" = list ];then
	printf '%-10s %-20s %s\n' DEVICE QEMU_MODEL STATUS
	for device in "${ALL_DEVICES[@]}";do
		model="$(device_model "$device")"
		if qemu_has_model "$model";then status=available;else status=unavailable;fi
		printf '%-10s %-20s %s\n' "$device" "$model" "$status"
	done
	exit 0
fi

if [ "$SELECT_MODE" = all ];then
	REQUESTED_DEVICES=("${ALL_DEVICES[@]}")
else
	REQUESTED_DEVICES=("$SELECTED_DEVICE")
fi

RUN_DEVICES=()
SKIPPED=0
for device in "${REQUESTED_DEVICES[@]}";do
	model="$(device_model "$device")"
	if qemu_has_model "$model";then
		RUN_DEVICES+=("$device")
	else
		echo "SKIP: $device (QEMU model $model is unavailable)"
		SKIPPED=$((SKIPPED+1))
	fi
done
[ "${#RUN_DEVICES[@]}" -gt 0 ]||exit 0

command -v dtc >/dev/null 2>&1||fail "missing dtc"
command -v timeout >/dev/null 2>&1||fail "missing timeout"
command -v python3 >/dev/null 2>&1||fail "missing python3"
command -v openssl >/dev/null 2>&1||fail "missing openssl"
command -v iperf3 >/dev/null 2>&1||fail "missing host iperf3"

if [ -z "${QEMU_ACCEL+x}" ];then
	QEMU_ACCEL="$("$TOPDIR/utils/qemu-accel.sh" "$QEMU")"
fi
if [ -z "${QEMU_CPU+x}" ];then
	if [ "$QEMU_ACCEL" = kvm ];then QEMU_CPU=host;else QEMU_CPU=cortex-a710;fi
fi
GUEST_QEMU_CPU="$QEMU_CPU"
unset QEMU_CPU
if [ "$STRESS" = 1 ]&&[ "$QEMU_ACCEL" != kvm ];then
	fail "--stress requires KVM acceleration"
fi
if [ "$STRESS" = 1 ]&&[ -z "${QEMU_MEM+x}" ];then
	QEMU_MEM=1024M
fi
QEMU_MEM="${QEMU_MEM:-256M}"

DTB="$BUILD_DIR/qemu-usernet-test.dtb"
MACHINE=(
	-machine "$QEMU_MACHINE" -accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU"
	-smp "$QEMU_SMP" -m "$QEMU_MEM" -display none -no-reboot
	-device virtio-rng-pci
)

if [ "$SKIP_BUILD" = 0 ];then
	BUILD_JOBS="$(nproc)"
	case "$BUILD_JOBS" in
		''|*[!0-9]*)BUILD_JOBS=1;;
	esac
	[ "$BUILD_JOBS" -ge 1 ]||BUILD_JOBS=1
	[ "$BUILD_JOBS" -le 8 ]||BUILD_JOBS=8
	env -u QEMU_CPU make -C "$TOPDIR" O="$BUILD_DIR" ARCH=arm64 -j"$BUILD_JOBS" all||
		fail "ARM64 build failed"
else
	for artifact in kernel.kern test-initramfs.cpio;do
		[ -s "$BUILD_DIR/$artifact" ]||
			fail "missing existing build artifact: $BUILD_DIR/$artifact"
	done
fi

"$QEMU" "${MACHINE[@]}" -machine dumpdtb="$DTB" \
	>/dev/null 2>&1||fail "QEMU device-tree generation failed"
dtc -I dtb -O dtb -o "$DTB" "$DTB" 2>/dev/null||
	fail "device-tree normalization failed"

PASSED=0
ECHO_TCP_PORT=19091
ECHO_UDP_PORT=19090
HTTP_PORT=19092
HTTPS_PORT=19093
IPERF_PORT=19094
IPERF_AUTH_PORT=19095
# iperf3 caps -P at 128; stress uses four servers for 512 concurrent streams.
IPERF_MASS_PORTS=(19096 19097 19098 19099)
ECHO_LOG="$BUILD_DIR/qemu-usernet-echo.log"
HTTP_LOG="$BUILD_DIR/qemu-usernet-http.log"
CLOCK_RECORDS="$BUILD_DIR/qemu-usernet-clock-records.log"
IPERF_LOG="$BUILD_DIR/qemu-usernet-iperf.log"
IPERF_AUTH_LOG="$BUILD_DIR/qemu-usernet-iperf-auth.log"
IPERF_MASS_PIDS=()
IPERF_MASS_LOGS=()
TLS_DIR="$BUILD_DIR/qemu-usernet-tls"
mkdir -p "$TLS_DIR"||fail "cannot create TLS test directory"
: >"$CLOCK_RECORDS"||fail "cannot create host clock request records"
openssl req -x509 -newkey rsa:2048 -nodes -sha256 -days 2 \
	-subj "/CN=AuxiliaryOS Network Test CA" \
	-addext "basicConstraints=critical,CA:TRUE" \
	-addext "keyUsage=critical,keyCertSign,cRLSign" \
	-keyout "$TLS_DIR/ca.key" -out "$TLS_DIR/ca.pem" \
	>/dev/null 2>&1||fail "cannot generate the TLS test CA"
openssl req -newkey rsa:2048 -nodes -sha256 \
	-subj "/CN=10.0.2.2" \
	-addext "subjectAltName=IP:10.0.2.2" \
	-addext "extendedKeyUsage=serverAuth" \
	-keyout "$TLS_DIR/server.key" -out "$TLS_DIR/server.csr" \
	>/dev/null 2>&1||fail "cannot generate the TLS server request"
openssl x509 -req -sha256 -days 2 -in "$TLS_DIR/server.csr" \
	-CA "$TLS_DIR/ca.pem" -CAkey "$TLS_DIR/ca.key" -CAcreateserial \
	-copy_extensions copy -out "$TLS_DIR/server.pem" \
	>/dev/null 2>&1||fail "cannot sign the TLS server certificate"
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 \
	-out "$TLS_DIR/iperf-private.pem" \
	>/dev/null 2>&1||fail "cannot generate the iperf3 authentication key"
openssl pkey -in "$TLS_DIR/iperf-private.pem" -pubout \
	-out "$TLS_DIR/iperf-public.pem" \
	>/dev/null 2>&1||fail "cannot extract the iperf3 public key"
IPERF_AUTH_HASH="$(
	printf '%s' '{auxiliary}auxiliary-network-test'|openssl dgst -sha256 -r
)"||fail "cannot hash the iperf3 test credentials"
IPERF_AUTH_HASH="${IPERF_AUTH_HASH%% *}"
printf 'auxiliary,%s\n' "$IPERF_AUTH_HASH" \
	>"$TLS_DIR/iperf-users.txt"||fail "cannot write iperf3 authorized users"

python3 "$TOPDIR/utils/network-echo-server.py" \
	--tcp-port "$ECHO_TCP_PORT" --udp-port "$ECHO_UDP_PORT" >"$ECHO_LOG" 2>&1&
ECHO_PID=$!
python3 "$TOPDIR/utils/network-http-server.py" \
	--http-port "$HTTP_PORT" --https-port "$HTTPS_PORT" \
	--certificate "$TLS_DIR/server.pem" --key "$TLS_DIR/server.key" \
	--ca-certificate "$TLS_DIR/ca.pem" \
	--iperf-public-key "$TLS_DIR/iperf-public.pem" \
	--clock-records "$CLOCK_RECORDS" >"$HTTP_LOG" 2>&1&
HTTP_PID=$!
iperf3 -s -B 127.0.0.1 -p "$IPERF_PORT" --forceflush >"$IPERF_LOG" 2>&1&
IPERF_PID=$!
iperf3 -s -B 127.0.0.1 -p "$IPERF_AUTH_PORT" --forceflush \
	--rsa-private-key-path "$TLS_DIR/iperf-private.pem" \
	--authorized-users-path "$TLS_DIR/iperf-users.txt" \
	--time-skew-threshold 300 >"$IPERF_AUTH_LOG" 2>&1&
IPERF_AUTH_PID=$!
if [ "$STRESS" = 1 ];then
	for mass_port in "${IPERF_MASS_PORTS[@]}";do
		mass_log="$BUILD_DIR/qemu-usernet-iperf-mass-$mass_port.log"
		IPERF_MASS_LOGS+=("$mass_log")
		iperf3 -s -B 127.0.0.1 -p "$mass_port" --forceflush >"$mass_log" 2>&1&
		IPERF_MASS_PIDS+=("$!")
	done
fi

stop_background(){
	local server_pid="$1" watchdog_pid
	[ -n "$server_pid" ]||return 0
	if kill "$server_pid" >/dev/null 2>&1;then
		(
			sleep 2
			kill -KILL "$server_pid" >/dev/null 2>&1||true
		)&
		watchdog_pid=$!
		wait "$server_pid" 2>/dev/null||true
		kill "$watchdog_pid" >/dev/null 2>&1||true
		wait "$watchdog_pid" 2>/dev/null||true
	else
		wait "$server_pid" 2>/dev/null||true
	fi
}
stop_servers(){
	local mass_pid
	for mass_pid in "${IPERF_MASS_PIDS[@]:-}";do
		stop_background "$mass_pid"
	done
	stop_background "${IPERF_AUTH_PID:-}"
	stop_background "${IPERF_PID:-}"
	stop_background "${HTTP_PID:-}"
	stop_background "${ECHO_PID:-}"
}
check_services(){
	local phase="$1"
	local mass_pid mass_port i
	if grep -qE '^network echo server:' "$ECHO_LOG";then
		fail "network echo server failed $phase"
	fi
	if grep -qE '^network HTTP server:' "$HTTP_LOG";then
		fail "network HTTP server failed $phase"
	fi
	kill -0 "$ECHO_PID" 2>/dev/null||
		fail "network echo server exited $phase"
	kill -0 "$HTTP_PID" 2>/dev/null||
		fail "network HTTP server exited $phase"
	kill -0 "$IPERF_PID" 2>/dev/null||
		fail "iperf3 server exited $phase"
	kill -0 "$IPERF_AUTH_PID" 2>/dev/null||
		fail "authenticated iperf3 server exited $phase"
	if [ "$STRESS" = 1 ];then
		i=0
		for mass_pid in "${IPERF_MASS_PIDS[@]}";do
			mass_port="${IPERF_MASS_PORTS[$i]}"
			kill -0 "$mass_pid" 2>/dev/null||
				fail "iperf3 mass server on $mass_port exited $phase"
			i=$((i+1))
		done
	fi
}
wait_for_marker(){
	local log="$1" marker="$2" label="$3"
	for ((_attempt=0;_attempt<100;_attempt++));do
		grep -qE "$marker" "$log"&&return 0
		check_services "during $label startup"
		sleep 0.02
	done
	fail "$label did not start"
}
trap stop_servers EXIT
wait_for_marker "$ECHO_LOG" '^network echo server ready[[:space:]]*$' \
	"network echo server"
wait_for_marker "$HTTP_LOG" '^network HTTP servers ready[[:space:]]*$' \
	"network HTTP servers"
for ((_attempt=0;_attempt<100;_attempt++));do
	grep -qE "Server listening on $IPERF_PORT" "$IPERF_LOG"&&break
	check_services "during iperf3 startup"
	sleep 0.02
done
grep -qE "Server listening on $IPERF_PORT" "$IPERF_LOG"||
	fail "iperf3 server did not start"
for ((_attempt=0;_attempt<100;_attempt++));do
	grep -qE "Server listening on $IPERF_AUTH_PORT" "$IPERF_AUTH_LOG"&&break
	check_services "during authenticated iperf3 startup"
	sleep 0.02
done
grep -qE "Server listening on $IPERF_AUTH_PORT" "$IPERF_AUTH_LOG"||
	fail "authenticated iperf3 server did not start"
if [ "$STRESS" = 1 ];then
	i=0
	for mass_port in "${IPERF_MASS_PORTS[@]}";do
		mass_log="${IPERF_MASS_LOGS[$i]}"
		for ((_attempt=0;_attempt<100;_attempt++));do
			grep -qE "Server listening on $mass_port" "$mass_log"&&break
			check_services "during iperf3 mass-$mass_port startup"
			sleep 0.02
		done
		grep -qE "Server listening on $mass_port" "$mass_log"||
			fail "iperf3 mass server on $mass_port did not start"
		i=$((i+1))
	done
fi
check_services "after startup"
if [ "$STRESS" = 1 ];then
	GUEST_TEST=network_stress_test
	QEMU_TIMEOUT=600s
else
	GUEST_TEST=network_test
	QEMU_TIMEOUT=90s
fi
for device in "${RUN_DEVICES[@]}";do
	check_services "before the $device test"
	model="$(device_model "$device")"
	NETWORK=(
		-netdev "user,id=nettest"
		-device "$model,netdev=nettest,mac=52:54:00:12:34:56"
	)
	DEVICE_DTB="$DTB"
	if [ "$device" = virtio-mmio ];then
		DEVICE_DTB="$BUILD_DIR/qemu-usernet-test-$device.dtb"
		"$QEMU" "${MACHINE[@]}" "${NETWORK[@]}" \
			-machine dumpdtb="$DEVICE_DTB" \
			>/dev/null 2>&1||fail "QEMU device-tree generation failed for $device"
		dtc -I dtb -O dtb -o "$DEVICE_DTB" "$DEVICE_DTB" 2>/dev/null||
			fail "device-tree normalization failed for $device"
	fi
	if [ "$device" = virtio ];then
		LOG="$BUILD_DIR/qemu-usernet-test.log"
		QEMU_LOG="$BUILD_DIR/qemu-usernet-qemu.log"
	else
		LOG="$BUILD_DIR/qemu-usernet-test-$device.log"
		QEMU_LOG="$BUILD_DIR/qemu-usernet-qemu-$device.log"
	fi
	: >"$LOG"
	: >"$QEMU_LOG"
	: >"$CLOCK_RECORDS"||fail "cannot reset host clock request records"
	timeout "$QEMU_TIMEOUT" "$QEMU" "${MACHINE[@]}" "${NETWORK[@]}" \
		-dtb "$DEVICE_DTB" -kernel "$BUILD_DIR/kernel.kern" \
		-initrd "$BUILD_DIR/test-initramfs.cpio" \
		-append "loglevel=6 usb_gadget_functions=adb $GUEST_TEST" \
		-serial "file:$LOG" \
		>"$QEMU_LOG" 2>&1
	qemu_status=$?
	case "$qemu_status" in
		0);;
		124)fail "$device network test timed out after $QEMU_TIMEOUT";;
		*)fail "$device network test exited with status $qemu_status";;
	esac
	check_services "during the $device test"

	if [ "$device" = virtio ]||[ "$device" = virtio-mmio ];then
		grep -aqE 'virtio-net: eth0: VirtIO network device|eth0: VirtIO MMIO device 1' "$LOG"||
			fail "$device VirtIO network device did not probe"
	fi
	if [ "$STRESS" = 1 ];then
		grep -aqE '^network iperf3 stress test passed[[:space:]]*$' "$LOG"||
			fail "$device iperf3 stress workload did not complete"
		grep -aqE '^network iperf3 single-stream passed[[:space:]]*$' "$LOG"||
			fail "$device iperf3 single-stream workload did not complete"
		grep -aqE '^network iperf3 multi-stream passed[[:space:]]*$' "$LOG"||
			fail "$device iperf3 multi-stream workload did not complete"
		grep -aqE '^network iperf3 mass-512 passed[[:space:]]*$' "$LOG"||
			fail "$device iperf3 512-stream workload did not complete"
		grep -aqE '^network tcp-mass-stress passed[[:space:]]*$' "$LOG"||
			fail "$device loopback 512 mutual TCP stress did not complete"
		grep -aqE '^tcp-mass-stress: 512 mutual TCP streams passed[[:space:]]*$' "$LOG"||
			fail "$device tcp-mass-stress did not report 512 mutual streams"
		grep -aq 'userspace init exited with 0' "$LOG"||
			fail "$device stress-test init did not exit successfully"
		if grep -aqE \
			'PANIC|Unhandled CPU Exception|recursive exception|unclaimed irq|FAIL:' \
			"$LOG";then
			fail "$device kernel failure found in serial log"
		fi
		PASSED=$((PASSED+1))
		echo "PASS: KVM iperf3 single/multi/512/bidir/UDP + loopback mass TCP (device=$device smp=$QEMU_SMP mem=$QEMU_MEM)"
		continue
	fi
	[ "$(grep -ac '^Unicast reply from 10\.0\.2\.2 ' "$LOG")" = 4 ]||
		fail "$device arping did not receive exactly four replies"
	grep -aqE '^Sent 4 probes, received 4 replies[[:space:]]*$' "$LOG"||
		fail "$device arping summary is not 4/4"
	grep -aqE '^4 packets transmitted, 4 packets received, 0% packet loss[[:space:]]*$' "$LOG"||
		fail "$device ping summary does not report four replies and zero loss"
	grep -aqE '^ktest network: [1-9][0-9]* passed, 0 failed[[:space:]]*$' "$LOG"||
		fail "$device focused socket and epoll regression failed"
	grep -aqE '^  pass: exchange a UDP datagram with the QEMU host[[:space:]]*$' "$LOG"||
		fail "$device external UDP transport test failed"
	grep -aqE '^  pass: exchange a TCP stream payload with the QEMU host[[:space:]]*$' "$LOG"||
		fail "$device external TCP transport test failed"
	grep -aqE '^ktest external network: [1-9][0-9]* passed, 0 failed[[:space:]]*$' "$LOG"||
		fail "$device external transport regression failed"
	GUEST_CLOCK="$(sed -n 's/^network guest clock: \([0-9-]\+\).*$/\1/p' "$LOG"|tail -1)"
	[ -n "$GUEST_CLOCK" ]||fail "$device did not report the guest wall clock"
	guest_epoch="$GUEST_CLOCK"
	checked_delta="$(python3 "$TOPDIR/utils/network_clock.py" \
		"$guest_epoch" "$CLOCK_RECORDS")"||
		fail "$device guest clock does not match its recorded host request sample"
	echo "  guest clock skew to request-time host sample: ${checked_delta}s"
	grep -aqE '^network HTTPS test passed[[:space:]]*$' "$LOG"||
		fail "$device HTTPS certificate and transfer regression failed"
	grep -aqE '^network iperf3 test passed[[:space:]]*$' "$LOG"||
		fail "$device upstream iperf3 TCP/UDP regression failed"
	grep -aqE '^network iperf3 authentication test passed[[:space:]]*$' "$LOG"||
		fail "$device iperf3 RSA authentication regression failed"
	grep -aqE '^network NTP authentication test passed[[:space:]]*$' "$LOG"||
		fail "$device NTP symmetric authentication regression failed"
	grep -aqE '^[0-9]+: eth0: <[^>]*UP[^>]*>.*mtu 1500' "$LOG"||
		fail "$device ip link output is missing the active eth0 interface"
	grep -aqE '^[[:space:]]+link/ether 52:54:00:12:34:56 brd ff:ff:ff:ff:ff:ff' "$LOG"||
		fail "$device ip link output is missing the Ethernet address"
	grep -aqE '^[[:space:]]+inet 10\.0\.2\.15/24 .* eth0' "$LOG"||
		fail "$device ip address output is missing the configured address"
	grep -aqE '^network command test passed[[:space:]]*$' "$LOG"||
		fail "$device guest network command sequence failed"
	grep -aq 'userspace init exited with 0' "$LOG"||
		fail "$device network test init did not exit successfully"
	if grep -aqE \
		'PANIC|Unhandled CPU Exception|recursive exception|unclaimed irq|FAIL:' \
		"$LOG";then
		fail "$device kernel failure found in serial log"
	fi

	PASSED=$((PASSED+1))
	printf 'PASS: QEMU user network ARP/ICMP/UDP/TCP (device=%s model=%s accel=%s cpu=%s)\n' \
		"$device" "$model" "$QEMU_ACCEL" "$GUEST_QEMU_CPU"
done

if [ "$SELECT_MODE" = all ];then
	echo "PASS: QEMU network device matrix ($PASSED passed, $SKIPPED skipped)"
fi
