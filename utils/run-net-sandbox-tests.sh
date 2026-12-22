#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# The network sandbox of a package, end to end. Three packages carry the
# same probe and are launched the way the desktop launches one: the first
# asks for the network and has the grant, the second does not ask, the third
# asks and has no grant. The first may reach the servers of this test and
# has to be refused every address, header, size and certificate the sandbox
# does not allow; the other two have to be refused everything.
#
# The certificates, the signing key and the packages are made for this run
# and reach the guest in a ramdisk of their own.

set -u

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR" || exit 1
BUILD_DIR="${O:-$TOPDIR/build-kvm}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
QEMU="${QEMU:-qemu-system-aarch64}"
QEMU_MACHINE="${QEMU_MACHINE:-virt,virtualization=off}"
if [ -z "${QEMU_ACCEL+x}" ];then
	QEMU_ACCEL="$("$TOPDIR/utils/qemu-accel.sh" "$QEMU")"
fi
GUEST_QEMU_CPU="${GUEST_QEMU_CPU:-${QEMU_CPU:-}}"
unset QEMU_CPU
if [ -z "$GUEST_QEMU_CPU" ];then
	if [ "$QEMU_ACCEL" = kvm ];then GUEST_QEMU_CPU=host;else GUEST_QEMU_CPU=cortex-a710;fi
fi
MACHINE=(-machine "$QEMU_MACHINE" -m 512M -accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU"
	-display none -no-reboot -device virtio-rng-pci)
CALLS=35
LOGDIR="$(mktemp -d "$BUILD_DIR/net-sandbox-tests.XXXXXX")"||exit 2
GUEST_LOG="$LOGDIR/guest.log"
EDGE_LOG="$LOGDIR/server-edge.log"
SERVERS=()
SERVER_PORT=""

# Ends every server and waits for it, so no listener outlives the test.
stop_servers(){
	local pid
	[ "${#SERVERS[@]}" -gt 0 ]||return 0
	kill "${SERVERS[@]}" >/dev/null 2>&1
	wait "${SERVERS[@]}" 2>/dev/null
	for pid in "${SERVERS[@]}";do
		[ ! -d "/proc/$pid" ]||return 1
	done
	SERVERS=()
}
trap stop_servers EXIT

fail(){
	echo "FAIL $1" >&2
	exit 1
}

# A server on a port it picks itself, which goes to SERVER_PORT.
start_server(){
	local name="$1" out="$LOGDIR/server-$1.out" waited=0
	shift
	: >"$LOGDIR/server-$name.log"
	python3 "$TOPDIR/utils/net-sandbox-server.py" --log "$LOGDIR/server-$name.log" "$@" >"$out" 2>&1&
	SERVERS+=("$!")
	while [ "$waited" -lt 50 ];do
		SERVER_PORT="$(sed -n 's/^port \([0-9]*\)$/\1/p' "$out")"
		[ -z "$SERVER_PORT" ]||return 0
		sleep 0.2
		waited=$((waited+1))
	done
	fail "the $name server did not start"
}

certificate(){
	openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -subj "/CN=net sandbox $1" \
		-addext "subjectAltName=IP:10.0.2.2" \
		-addext "basicConstraints=critical,CA:TRUE" \
		-addext "keyUsage=critical,digitalSignature,keyCertSign" \
		-not_before 20200101000000Z -not_after 20400101000000Z \
		-keyout "$LOGDIR/$1.key" -out "$LOGDIR/$1.crt" >/dev/null 2>&1||fail "cannot make the $1 certificate"
}

# What a package saved, from the line the guest printed for it.
results(){
	sed -n "s/^NET_SANDBOX $1: \"\([^\"]*\)\".*\$/\1/p" "$GUEST_LOG"|head -n 1
}

expect(){
	local name="$1" value="$2"
	case " $GRANTED " in
		*" $name=$value "*)return 0;;
	esac
	fail "$name is not $value: $GRANTED"
}

# Every call of a package without the network ends in EPERM.
expect_refused(){
	local package="$1" status total refused
	status="$(results "$package")"
	[ -n "$status" ]||fail "$package did not report"
	total="$(echo "$status"|wc -w)"
	refused="$(echo "$status"|tr ' ' '\n'|grep -c '=errno:1$')"
	[ "$total" = "$CALLS" ]||fail "$package made $total calls, not $CALLS: $status"
	[ "$refused" = "$CALLS" ]||fail "$package got through: $status"
}

certificate trusted
# One that belongs to nobody the guest knows.
certificate stranger
python3 "$TOPDIR/tests/extpkg/net-sandbox/build.py" --work "$LOGDIR" --trust "$LOGDIR/trusted.crt" \
	--output "$LOGDIR/packages.cpio" >"$LOGDIR/build.log" 2>&1||fail "cannot build the packages"
{ cat "$BUILD_DIR/test-initramfs.cpio"&&cat "$LOGDIR/packages.cpio"; } >"$LOGDIR/initrd"||
	fail "cannot write the ramdisk"

start_server edge
EDGE_PORT="$SERVER_PORT"
start_server tls --cert "$LOGDIR/trusted.crt" --key "$LOGDIR/trusted.key"
TLS_PORT="$SERVER_PORT"
start_server tlsbad --cert "$LOGDIR/stranger.crt" --key "$LOGDIR/stranger.key"
TLSBAD_PORT="$SERVER_PORT"

"$QEMU" "${MACHINE[@]}" -machine "dumpdtb=$LOGDIR/virt.dtb" >/dev/null 2>&1||fail "cannot dump device tree"
dtc -I dtb -O dtb -o "$LOGDIR/virt.dtb" "$LOGDIR/virt.dtb" 2>/dev/null||fail "dtc failed"
timeout 600 "$QEMU" "${MACHINE[@]}" -dtb "$LOGDIR/virt.dtb" \
	-kernel "$BUILD_DIR/kernel.kern" -initrd "$LOGDIR/initrd" \
	-device virtio-gpu-pci,xres=1024,yres=768 \
	-append "loglevel=6 network_sandbox_test=$EDGE_PORT,$TLS_PORT,$TLSBAD_PORT usb_gadget_functions=adb" \
	-serial "file:$GUEST_LOG" >"$LOGDIR/qemu.log" 2>&1
status=$?
rm -f "$LOGDIR/initrd"
[ "$status" -ne 124 ]||fail "the guest timed out"
[ "$status" -eq 0 ]||fail "the guest exited with status $status"
if grep -aqE 'PANIC|Unhandled CPU Exception|recursive exception|FAIL:' "$GUEST_LOG";then
	fail "the guest logged a kernel failure"
fi
grep -aq 'NET_SANDBOX_OK' "$GUEST_LOG"||fail "the guest did not finish"

GRANTED="$(results net-sandbox)"
[ -n "$GRANTED" ]||fail "net-sandbox did not report"
[ "$(echo "$GRANTED"|wc -w)" = "$CALLS" ]||fail "net-sandbox did not make $CALLS calls: $GRANTED"
# The calls that have to work.
for name in good allowed chunked post tls;do expect "$name" status:200;done
# The addresses a package may not reach.
for name in loopback loopback6 linklocal linkname private private10 privatename unspecified multicast mapped;do
	expect "$name" errno:13
done
# The headers the client writes itself.
for name in host length encoding connection twice crlf;do expect "$name" errno:22;done
# The time and the size of an answer, and its framing.
expect drip errno:110
expect toolarge errno:27
for name in badchunk badcrlf clte;do expect "$name" errno:71;done
# The limits of a request, and one that just fits.
for name in bigbody manyheaders;do expect "$name" errno:7;done
for name in toolong noheaders longname longername;do expect "$name" errno:22;done
expect limitsok status:404
# The certificate of the server.
expect tlsname errno:13
expect tlsuntrusted errno:129

# What the servers saw: each good call once, and nothing the sandbox refused.
[ "$(grep -ac '^GET /ok$' "$EDGE_LOG")" = 2 ]||fail "the edge server did not get the two good calls once each"
[ "$(grep -ac '^POST /post$' "$EDGE_LOG")" = 1 ]||fail "the edge server did not get the body once"
grep -aq '^body sandbox body$' "$EDGE_LOG"||fail "the body did not arrive whole"
grep -aq '^GET /limits$' "$EDGE_LOG"||fail "the request within the limits did not arrive"
if grep -aq '/refused' "$EDGE_LOG";then fail "a request the sandbox refused reached the server";fi
if grep -aq 'Injected' "$EDGE_LOG";then fail "the injected header reached the server";fi
if grep -aqi '^header host: other.test' "$EDGE_LOG";then fail "a package sent a host header of its own";fi
[ ! -s "$LOGDIR/server-tlsbad.log" ]||fail "a request reached the server with the stranger certificate"

expect_refused net-sandbox-noperm
expect_refused net-sandbox-nogrant

stop_servers||fail "a server outlived the test"
echo "PASS package network sandbox tests"
echo "logs: $LOGDIR"
