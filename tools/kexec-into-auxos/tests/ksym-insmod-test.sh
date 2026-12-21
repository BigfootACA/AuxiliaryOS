#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Focused host checks for ksym-insmod's proc/sysfs and module file paths.
set -u

here=$(cd "$(dirname "$0")" && pwd)
top=${1:-$(cd "$here/../../.." && pwd)}
top=$(cd "$top" && pwd)
kexec="$top/tools/kexec-into-auxos"
: "${TMPDIR:?TMPDIR must point into the session build directory}"
work=$(mktemp -d "$TMPDIR/ksym-insmod.XXXXXX")
trap 'rm -rf "$work"' EXIT
pass=0
fail=0

check() {
	local name=$1
	shift
	if "$@"; then
		printf 'PASS: %s\n' "$name"
		pass=$((pass + 1))
	else
		printf 'FAIL: %s\n' "$name"
		fail=$((fail + 1))
	fi
}

cc -O2 -Wall -I"$kexec" -o "$work/ksym-insmod" "$here/ksym-insmod-test.c"
printf 'ffffffc080000000 T printk\n' > "$work/kallsyms"
printf 'not an ELF module\n' > "$work/module"
mkfifo "$work/kptr-fifo" "$work/module-fifo"
ln -s "$work/kptr-fifo" "$work/kptr-link"
ln -s "$work/module-fifo" "$work/module-link"

run() {
	local module=$1 kptr=$2 rc
	if env KIA_TEST_KALLSYMS="$work/kallsyms" KIA_TEST_KPTR_RESTRICT="$kptr" \
		timeout 3 "$work/ksym-insmod" "$module" >"$work/out" 2>&1; then
		rc=0
	else
		rc=$?
	fi
	[ "$rc" -ne 0 ] && [ "$rc" -ne 124 ]
}

restores_kptr() {
	local value
	if run "$work/module" "$work/kptr"; then
		value=$(cat "$work/kptr")
	else
		return 1
	fi
	[ "$value" = "1" ]
}

leaves_kptr_untouched() {
	local stamp
	printf '1\n' > "$work/kptr"
	touch -d @1000000000 "$work/kptr"
	run "$work/module" "$work/kptr" || return 1
	stamp=$(stat -c %Y "$work/kptr") || return 1
	[ "$stamp" = "1000000000" ] && [ "$(cat "$work/kptr")" = "1" ]
}

check "ksym-insmod does not follow kptr_restrict symlinks to FIFOs" \
	run "$work/module" "$work/kptr-link"
printf '1\n' > "$work/kptr"
check "ksym-insmod keeps kptr_restrict set after reading kallsyms" restores_kptr
check "ksym-insmod leaves kptr_restrict untouched" leaves_kptr_untouched
check "ksym-insmod refuses module FIFOs without blocking" \
	run "$work/module-fifo" "$work/kptr"
check "ksym-insmod refuses module symlinks to FIFOs without blocking" \
	run "$work/module-link" "$work/kptr"

printf 'ksym-insmod-test: %d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
