#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu

fail()
{
	echo "FAIL: $*" >&2
	exit 1
}

events()
{
	pattern=" DEBUG: apphost\[[0-9]+\]: activity=apphost-test event=$1( |$)"
	logctl -l 7 -t apphost | grep -E "$pattern"
}

wait_event()
{
	i=0
	while ! events "$1"; do
		i=$((i + 1))
		[ "$i" -lt 15 ] || fail "missing apphost event: $1"
		sleep 1
	done
}

exec_status=0
exec_output=$(/bin/apphost 3 apphost-test.main 3</ 2>&1) || exec_status=$?
if [ "$exec_status" -ne 1 ] || [ "$exec_output" != "apphost: identity rejected" ]; then
	printf '%s\n' "$exec_output"
	fail "executing the shipped apphost did not reach its identity guard (exit $exec_status)"
fi
echo 'PASS: executing the shipped apphost reaches its identity guard'
if [ "$#" -gt 0 ] && [ "$1" = --exec-only ]; then exit 0; fi

confctl --ns system set /desktop/shell/theme_pack '"material3-dark"'
# Let the package traverse the fixture directories and read only the theme.
busctl call /system/config SetMode '{"path":"/desktop","value":457}'
busctl call /system/config SetMode '{"path":"/desktop/shell","value":493}'
busctl call /system/config SetMode '{"path":"/desktop/shell/theme_pack","value":420}'

pkg install /tests/extpkg/fixtures/apphost-test.zip
pkg list | grep -q '^apphost-test'
pkgd pkg launch apphost-test apphost-test.main
wait_event first-present
confctl --ns system set /desktop/shell/theme_pack '"material3-light"'
wait_event rebuild
i=0
while [ "$(events first-present | wc -l)" -lt 2 ]; do
	i=$((i + 1))
	[ "$i" -lt 15 ] || fail "rebuilt apphost did not present a new frame"
	sleep 1
done
if events close; then
	fail "rebuilding a live apphost reported a close"
fi
sleep 1
i=0
input_seen=0
while ! events 'close source=script-input'; do
	i=$((i + 1))
	[ "$i" -lt 15 ] || fail "missing apphost event: close source=script-input"
	busctl call /desktop/wm/0 InjectKey '{"code":28,"pressed":true}'
	busctl call /desktop/wm/0 InjectKey '{"code":28,"pressed":false}'
	if [ "$input_seen" -eq 0 ]; then
		j=0
		while ! events input-enter; do
			j=$((j + 1))
			[ "$j" -lt 5 ] || fail "missing apphost event: input-enter"
			sleep 1
		done
		input_seen=1
	fi
	sleep 1
done
[ "$input_seen" -eq 1 ] || fail "missing apphost input"
[ "$(events close | wc -l)" -eq 1 ] || fail "apphost reported multiple closes"
pkg remove apphost-test
echo 'signed apphost package install launch first-frame close passed'
