#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Focused end-to-end test of the Telegram Bot package: a mock Bot API server
# on the host answers the good token with two chats and takes a message back,
# and answers the hostile token with a document nested deeper than the reader
# of the package accepts. The guest has to report the first and refuse the
# second.
#
# The second part is the security of the sandbox. The guest asks for every
# call that has to be refused: an address the system does not allow, a name
# that points at one, a header the client writes itself, a header that
# comes twice, a body that comes too late, a body that is too large and a
# certificate that does not belong to the name. A package whose manifest
# does not ask for the network has to be refused everywhere.
#
# The certificate of the mock server and its key are test fixtures: they
# sign nothing but the mock server, and only the guest of this test trusts
# them. The key of the package signer stays out of the tree.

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
LOGDIR="$(mktemp -d "$BUILD_DIR/telegram-tests.XXXXXX")"||exit 2
DTB="$LOGDIR/virt.dtb"
CA_CERT="$TOPDIR/tests/extpkg/fixtures/telegram-mock-tls.pem"
CA_KEY="$TOPDIR/tests/extpkg/fixtures/telegram-mock-tls.key"
SERVERS=()
SERVER_PID=""
SERVER_PORT=""

fail(){
	echo "FAIL $1" >&2
	cleanup
	exit 1
}

# Ends every server and waits for it, so no listener outlives the test.
stop_servers(){
	local pid
	for pid in "${SERVERS[@]}";do
		[ -n "$pid" ]&&kill "$pid" >/dev/null 2>&1
	done
	for pid in "${SERVERS[@]}";do
		[ -n "$pid" ]&&wait "$pid" 2>/dev/null
	done
	for pid in "${SERVERS[@]}";do
		if [ -n "$pid" ]&&[ -d "/proc/$pid" ];then
			echo "a mock server is still running" >&2
			return 1
		fi
	done
	return 0
}

cleanup(){
	stop_servers
	return 0
}
trap cleanup EXIT

"$QEMU" "${MACHINE[@]}" -machine "dumpdtb=$DTB" >/dev/null 2>&1||
	fail "cannot dump device tree"
env -u QEMU_CPU dtc -I dtb -O dtb -o "$DTB" "$DTB" 2>/dev/null||fail "dtc failed"

# The mock server, on a port it picks itself. The process id and the port
# stay in the shell that starts it, so the cleanup can end the server.
start_server(){
	local name="$1" log="$2" waited=0
	local out="$LOGDIR/$name.out"
	shift 2
	: >"$log"
	: >"$out"
	python3 "$TOPDIR/utils/telegram-mock-server.py" --port 0 --log "$log"\
		"$@" >"$out" 2>&1&
	SERVER_PID=$!
	SERVERS+=("$SERVER_PID")
	while [ "$waited" -lt 50 ];do
		SERVER_PORT=$(sed -n 's/^listening on [a-z]*:\/\/127\.0\.0\.1:\([0-9]*\)$/\1/p' \
			"$out" 2>/dev/null|head -1)
		if [ -n "$SERVER_PORT" ];then return 0;fi
		sleep 0.2
		waited=$((waited + 1))
	done
	return 1
}

run_guest(){
	local name="$1" args="$2" status
	timeout 600 "$QEMU" "${MACHINE[@]}" -dtb "$DTB" \
		-kernel "$BUILD_DIR/kernel.kern" -initrd "$BUILD_DIR/test-initramfs.cpio" \
		-device virtio-gpu-pci,xres=1024,yres=768 \
		-append "loglevel=6 $args usb_gadget_functions=adb" \
		-serial "file:$LOGDIR/$name.log" >"$LOGDIR/$name-qemu.log" 2>&1
	status=$?
	case "$status" in
		0);;
		124)fail "$name test timed out";;
		*)fail "$name test exited with status $status";;
	esac
	if grep -aqE 'PANIC|Unhandled CPU Exception|recursive exception|FAIL:' \
		"$LOGDIR/$name.log";then
		fail "$name test logged a kernel failure"
	fi
}

# ---------------------------------------------------------------- the package
start_server good "$LOGDIR/server-good.log"||
	fail "the mock API server did not start"
GOOD_PID="$SERVER_PID";GOOD_PORT="$SERVER_PORT"
[ -n "$GOOD_PORT" ]||fail "the mock API server took no port"
start_server hostile "$LOGDIR/server-hostile.log"||
	fail "the mock API server did not start"
HOSTILE_PID="$SERVER_PID";HOSTILE_PORT="$SERVER_PORT"
[ -n "$HOSTILE_PORT" ]||fail "the mock API server took no port"

run_guest good "telegram_bot_test=$GOOD_PORT:TESTTOKEN:updates=2"
grep -aq 'updates=2 contacts=2 selected=100 sent=1 status=200' \
	"$LOGDIR/good.log"||fail "the good token did not report the contacts"
grep -aq 'guard=ok' "$LOGDIR/good.log"||
	fail "the sandbox let a malformed header through"
grep -aq 'GET /botTESTTOKEN/getUpdates' "$LOGDIR/server-good.log"||
	fail "the package did not fetch the updates"
grep -aq 'POST /botTESTTOKEN/sendMessage' "$LOGDIR/server-good.log"||
	fail "the package did not send its answer"
if grep -aq 'Injected' "$LOGDIR/server-good.log";then
	fail "the injected header reached the server"
fi
[ "$(grep -ac 'GET /botTESTTOKEN/getUpdates' "$LOGDIR/server-good.log")" = 1 ]||
	fail "the package asked the server more than once"

# The answer with a string of escapes: it decodes to more bytes than the
# reader of the package allows, so the package has to refuse it.
run_guest big "telegram_bot_test=$GOOD_PORT:BIGTOKEN:error=string"
grep -aq 'error=string too long' "$LOGDIR/big.log"||
	fail "the package read a string that was too long"
grep -aq 'GET /botBIGTOKEN/getUpdates' "$LOGDIR/server-good.log"||
	fail "the package did not fetch the long answer"

run_guest hostile "telegram_bot_test=$HOSTILE_PORT:HOSTILETOKEN:error=too"
grep -aq 'error=too deep' "$LOGDIR/hostile.log"||
	fail "the hostile token was not refused"
grep -aq 'GET /botHOSTILETOKEN/getUpdates' "$LOGDIR/server-hostile.log"||
	fail "the package did not fetch the hostile updates"
if grep -aq 'POST /botHOSTILETOKEN/sendMessage' "$LOGDIR/server-hostile.log";then
	fail "the package answered a document it refused to read"
fi
[ "$(grep -ac 'GET /botHOSTILETOKEN/getUpdates' "$LOGDIR/server-hostile.log")" = 1 ]||
	fail "the package asked the server more than once"

# ---------------------------------------------------------------- the sandbox
[ -f "$CA_CERT" ]||fail "the certificate of the mock server is missing"
[ -f "$CA_KEY" ]||fail "the key of the mock server is missing"

# A certificate that belongs to nobody the guest knows.
openssl req -x509 -newkey rsa:2048 -nodes -subj "/CN=telegram mock stranger" \
	-addext "subjectAltName=IP:10.0.2.2" \
	-addext "basicConstraints=critical,CA:TRUE" \
	-addext "keyUsage=critical,digitalSignature,keyEncipherment,keyCertSign" \
	-not_before 20200101000000Z -not_after 20400101000000Z \
	-keyout "$LOGDIR/tls-bad.key" -out "$LOGDIR/tls-bad.crt" \
	>/dev/null 2>&1||fail "cannot ask for a stranger certificate"

start_server edge "$LOGDIR/server-edge.log"||
	fail "the edge server did not start"
EDGE_PID="$SERVER_PID";EDGE_PORT="$SERVER_PORT"
start_server tls "$LOGDIR/server-tls.log" \
	--cert "$CA_CERT" --key "$CA_KEY"||
	fail "the secure server did not start"
TLS_PID="$SERVER_PID";TLS_PORT="$SERVER_PORT"
start_server tlsbad "$LOGDIR/server-tlsbad.log" \
	--cert "$LOGDIR/tls-bad.crt" --key "$LOGDIR/tls-bad.key"||
	fail "the stranger server did not start"
TLSBAD_PID="$SERVER_PID";TLSBAD_PORT="$SERVER_PORT"

run_guest security "telegram_bot_security=$EDGE_PORT,$TLS_PORT,$TLSBAD_PORT"
grep -aq 'TELEGRAM_SECURITY_OK' "$LOGDIR/security.log"||
	fail "the security test did not finish"

STATUS=$(sed -n 's/^TELEGRAM_SECURITY: "\([^"]*\)".*$/\1/p' "$LOGDIR/security.log"|head -1)
[ -n "$STATUS" ]||fail "the package did not report the security results"
NOPERM=$(sed -n 's/^TELEGRAM_NOPERM: "\([^"]*\)".*$/\1/p' "$LOGDIR/security.log"|head -1)
[ -n "$NOPERM" ]||fail "the package without the permission did not report"
NOGRANT=$(sed -n 's/^TELEGRAM_NOGRANT: "\([^"]*\)".*$/\1/p' "$LOGDIR/security.log"|head -1)
[ -n "$NOGRANT" ]||fail "the package without the grant did not report"

expect(){
	local name="$1" value="$2"
	case " $STATUS " in
		*" $name=$value "*)return 0;;
	esac
	fail "$name is not $value: $STATUS"
}

# The calls that have to work.
expect good status:200
expect allowed status:200
expect chunked status:200
expect tls status:200
# The addresses a package may not reach.
expect loopback errno:13
expect loopback6 errno:13
expect linklocal errno:13
expect linkname errno:13
expect private errno:13
expect private10 errno:13
expect privatename errno:13
expect unspecified errno:13
expect multicast errno:13
expect mapped errno:13
# The headers the client writes itself.
expect host errno:22
expect length errno:22
expect encoding errno:22
expect connection errno:22
expect twice errno:22
expect crlf errno:22
# The limits of the request.
expect drip errno:110
expect toolarge errno:27
expect badchunk errno:71
expect badcrlf errno:71
expect toolong errno:22
# The framing of the answer: a length and an encoding at once.
expect clte errno:71
# The limits of the request the sandbox refuses.
expect bigbody errno:7
expect manyheaders errno:7
expect longname errno:22
expect longername errno:22
# The same request within the limits goes out.
expect limitsok status:404
# The certificate of the server.
expect tlsname errno:13
expect tlsuntrusted errno:129

# No header the package tried to smuggle ever reached a server.
if grep -aq 'Injected' "$LOGDIR/server-edge.log";then
	fail "the injected header reached the server"
fi
if grep -aqi '^header host: other.test' "$LOGDIR/server-edge.log";then
	fail "the package sent a host header of its own"
fi

# A request the sandbox had to refuse never reaches a server.
if grep -aq 'GET /refused' "$LOGDIR/server-edge.log";then
	fail "a request the sandbox refused reached the server"
fi
grep -aq 'GET /limits' "$LOGDIR/server-edge.log"||
	fail "the request within the limits did not reach the server"

# The package without the permission is refused everywhere.
TOTAL=$(echo "$NOPERM"|wc -w)
DENIED=$(echo "$NOPERM"|tr ' ' '\n'|grep -c '=errno:1$')
[ "$TOTAL" = "$DENIED" ]||
	fail "the package without the permission got through: $NOPERM"
[ "$TOTAL" = 33 ]||fail "the probe ran $TOTAL calls, not 33"
if echo "$NOPERM"|grep -q 'status:';then
	fail "the package without the permission reached a server: $NOPERM"
fi

# The package that asks for the network without a grant is refused as well.
GRANTED=$(echo "$NOGRANT"|wc -w)
REFUSED=$(echo "$NOGRANT"|tr ' ' '\n'|grep -c '=errno:1$')
[ "$GRANTED" = "$REFUSED" ]||
	fail "the package without the grant got through: $NOGRANT"
[ "$GRANTED" = 33 ]||fail "the probe of the package without the grant ran $GRANTED calls, not 33"
if echo "$NOGRANT"|grep -q 'status:';then
	fail "the package without the grant reached a server: $NOGRANT"
fi

# No server outlives the test.
stop_servers||fail "a mock server outlived the test"

echo "PASS telegram bot package tests"
echo "logs: $LOGDIR"
