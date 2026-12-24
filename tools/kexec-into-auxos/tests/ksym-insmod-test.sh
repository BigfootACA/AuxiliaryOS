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

# run_env VAR=VALUE...: the loader's exit status, with VARs and the plain fixtures
run_env() {
	rm -f "$work/seen"
	env KIA_TEST_KALLSYMS="$work/kallsyms" KIA_TEST_KPTR_RESTRICT="$work/kptr" \
		KIA_TEST_KPTR_SEEN="$work/seen" "$@" \
		timeout 3 "$work/ksym-insmod" "$work/module" >"$work/out" 2>&1
}

# reads_with OLD SEEN: kptr_restrict is OLD before and after, SEEN while kallsyms is read
reads_with() {
	local rc=0
	printf '%s\n' "$1" > "$work/kptr"
	run_env || rc=$?
	[ "$rc" -eq 1 ] && [ "$(cat "$work/seen")" = "$2" ] && [ "$(cat "$work/kptr")" = "$1" ]
}

restores_when_kallsyms_fails() {
	local rc=0
	printf '2\n' > "$work/kptr"
	run_env KIA_TEST_KALLSYMS="$work/missing" || rc=$?
	[ "$rc" -eq 1 ] && [ "$(cat "$work/kptr")" = "2" ] &&
		grep -q 'cannot read /proc/kallsyms' "$work/out"
}

restores_before_a_signal() {
	local rc=0
	printf '2\n' > "$work/kptr"
	run_env KIA_TEST_KPTR_SIGNAL=1 || rc=$?
	[ "$rc" -eq 143 ] && [ "$(cat "$work/seen")" = "1" ] && [ "$(cat "$work/kptr")" = "2" ]
}

reports_a_failed_restore() {
	local rc=0
	printf '2\n' > "$work/kptr"
	run_env KIA_TEST_KPTR_REFUSE=2 || rc=$?
	[ "$rc" -eq 1 ] && grep -q 'cannot set kptr_restrict back to 2' "$work/out"
}

# The test is the other loader: it holds the lock with the value lowered to 1,
# puts 2 back and unlocks. Ours has to wait, and then lower the value itself.
waits_for_another_loader() {
	local rc=0 pid
	printf '1\n' > "$work/kptr"
	exec 9<"$work/kptr"
	flock 9
	run_env 9<&- &
	pid=$!
	env KIA_TEST_KALLSYMS="$work/kallsyms" KIA_TEST_KPTR_RESTRICT="$work/kptr" \
		KIA_TEST_KPTR_SEEN="$work/early" \
		timeout 1 "$work/ksym-insmod" "$work/module" >/dev/null 2>&1 9<&- || rc=$?
	printf '2\n' > "$work/kptr"
	flock -u 9
	exec 9<&-
	[ "$rc" -eq 124 ] && [ ! -e "$work/early" ] || { wait "$pid"; return 1; }
	rc=0
	wait "$pid" || rc=$?
	[ "$rc" -eq 1 ] && [ "$(cat "$work/seen")" = "1" ] && [ "$(cat "$work/kptr")" = "2" ]
}

check "ksym-insmod does not follow kptr_restrict symlinks to FIFOs" \
	run "$work/module" "$work/kptr-link"
printf '1\n' > "$work/kptr"
check "ksym-insmod keeps kptr_restrict set after reading kallsyms" restores_kptr
check "ksym-insmod leaves a kptr_restrict of 1 untouched" leaves_kptr_untouched
check "ksym-insmod leaves a kptr_restrict of 0 alone" reads_with 0 0
check "ksym-insmod leaves a kptr_restrict of 1 alone" reads_with 1 1
check "ksym-insmod has a kptr_restrict of 2 at 1 only while it reads kallsyms" reads_with 2 1
check "ksym-insmod puts kptr_restrict back when kallsyms cannot be read" restores_when_kallsyms_fails
check "ksym-insmod puts kptr_restrict back before a signal ends it" restores_before_a_signal
check "ksym-insmod stops when kptr_restrict cannot be put back" reports_a_failed_restore
check "ksym-insmod waits until another loader has put kptr_restrict back" waits_for_another_loader
printf '1\n' > "$work/kptr"
check "ksym-insmod refuses module FIFOs without blocking" \
	run "$work/module-fifo" "$work/kptr"
check "ksym-insmod refuses module symlinks to FIFOs without blocking" \
	run "$work/module-link" "$work/kptr"

printf 'ksym-insmod-test: %d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
