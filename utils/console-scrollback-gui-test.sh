#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later

input=/tmp/sb-input.log
gui=/tmp/sb-gui.log

console-scrollback-input </dev/null >"$input" 2>&1 &
input_pid=$!
n=0
while ! grep -q "console-scrollback-input: ready" "$input"; do
	sleep 0.1
	n=$((n + 1))
	if [ "$n" -ge 100 ]; then
		echo "SBINPUT_FAIL $input_pid"
		exit 1
	fi
done

screen-test </dev/null >"$gui" 2>&1 &
gui_pid=$!
sleep 0.5
cat "$gui"
echo "SBGUI $gui_pid $input_pid"

wait "$input_pid"
input_status=$?
grep -q "userspace received volume key events" "$input"
userspace_status=$?
kill "$gui_pid" 2>/dev/null
echo "SBUSER $input_status $userspace_status"
exit $((input_status || userspace_status))
