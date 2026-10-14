#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Source once in a runner that owns daemonized QEMU and console processes.

QEMU_TEST_UTILS="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
qemu_test_cleanup_arguments=()
qemu_test_cleanup_children=()

qemu_test_register_guest(){
	qemu_test_cleanup_arguments+=(--guest "$1" "$2")
}

qemu_test_register_child(){
	qemu_test_cleanup_arguments+=(--child "$1")
	qemu_test_cleanup_children+=("$1")
}

qemu_test_cleanup_exit(){
	local result=$? child
	trap - EXIT
	trap '' INT TERM HUP
	if ! python3 "$QEMU_TEST_UTILS/qemu-test-cleanup.py" "${qemu_test_cleanup_arguments[@]}";then
		if [ "$result" = 0 ];then result=1;fi
	fi
	for child in "${qemu_test_cleanup_children[@]}";do
		wait "$child" 2>/dev/null || true
	done
	exit "$result"
}

trap qemu_test_cleanup_exit EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
