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

wait_rebuild_present()
{
	if ! timeout 30 sh -c '
		logctl -f -m 2 -e "event=first-present" -l 7 -t apphost &
		present_waiter=$!
		logctl -f -m 1 -e "event=rebuild" -l 7 -t apphost &
		rebuild_waiter=$!
		confctl --ns system set /desktop/shell/theme_pack "\"material3-light\"" || exit 1
		wait "$rebuild_waiter" || exit 1
		wait "$present_waiter"
	' apphost-rebuild; then
		fail "rebuilt apphost did not present a new frame"
	fi
}

launch_and_wait_present()
{
	if ! timeout 30 sh -c '
		logctl -f -m 1 -e "event=first-present" -l 7 -t apphost &
		waiter=$!
		pkgd pkg launch apphost-test apphost-test.main || exit 1
		wait "$waiter"
	' apphost-launch; then
		fail "apphost did not present its first frame"
	fi
}

start_input_and_wait_close()
{
	if ! timeout 30 sh -c '
		logctl -f -m 1 -e "event=input-enter" -l 7 -t apphost &
		input_waiter=$!
		logctl -f -m 1 -e "event=close source=script-input" -l 7 -t apphost &
		close_waiter=$!
		esysctl start apphost-input-test || exit 1
		wait "$input_waiter" || exit 1
		wait "$close_waiter"
	' apphost-input; then
		fail "input helper did not deliver Enter and close the apphost"
	fi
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
# Only what the desktop session launches may open a window.
/kifs/bin/desktop-test-shell --launch apphost-test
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
start_input_and_wait_close
[ "$(events close | wc -l)" -eq 1 ] || fail "apphost reported multiple closes"
pkg remove apphost-test
echo 'signed apphost package install launch first-frame close passed'
