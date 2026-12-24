#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Exercise akl_insmod's live kallsyms and kptr_restrict boundary with fixtures.
set -u

loader=${1:?usage: kptr-restrict-test.sh LOADER}
: "${TMPDIR:?TMPDIR must point into the session build directory}"
work=$(mktemp -d "$TMPDIR/akl-kptr.XXXXXX")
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

run_live_insmod() {
	local module=$1 kptr=$2 params=${3:-} digest rc
	digest=$(sha256sum "$module" | awk '{print $1}') || return 1
	if env -u AKL_TEST_KALLSYMS AKL_TEST_LIVE_KALLSYMS="$work/kallsyms" \
		AKL_TEST_KPTR_RESTRICT="$kptr" timeout 3 \
		"$loader" insmod "$module" "$params" "$digest" >"$work/out" 2>&1; then
		return 0
	else
		rc=$?
	fi
	if [ "$rc" -ne 2 ]; then
		return "$rc"
	fi
	env -u AKL_TEST_KALLSYMS AKL_TEST_LIVE_KALLSYMS="$work/kallsyms" \
		AKL_TEST_KPTR_RESTRICT="$kptr" timeout 3 \
		"$loader" insmod "$module" "$params" >"$work/out" 2>&1
}

quick_failure() {
	local rc
	if run_live_insmod "$work/module" "$1"; then
		rc=0
	else
		rc=$?
	fi
	if [ "$rc" -ne 0 ] && [ "$rc" -ne 124 ] && grep -Eq 'ELF|module' "$work/out"; then
		return 0
	fi
	cat "$work/out"
	return 1
}

restores_regular_value() {
	local rc
	local value
	if run_live_insmod "$work/module" "$work/kptr"; then
		rc=0
	else
		rc=$?
	fi
	value=$(cat "$work/kptr")
	[ "$rc" -ne 0 ] && [ "$rc" -ne 124 ] && [ "$value" = "1" ]
}

leaves_regular_value_untouched() {
	local rc stamp
	printf '1\n' > "$work/kptr"
	touch -d @1000000000 "$work/kptr"
	if run_live_insmod "$work/module" "$work/kptr"; then
		rc=0
	else
		rc=$?
	fi
	stamp=$(stat -c %Y "$work/kptr") || return 1
	[ "$rc" -ne 0 ] && [ "$rc" -ne 124 ] && [ "$stamp" = "1000000000" ] &&
		[ "$(cat "$work/kptr")" = "1" ]
}

# reads_with OLD SEEN: kptr_restrict is OLD before and after, SEEN while kallsyms is read
reads_with() {
	local rc
	printf '%s\n' "$1" > "$work/kptr"
	rm -f "$work/seen"
	if AKL_TEST_KPTR_SEEN="$work/seen" run_live_insmod "$work/module" "$work/kptr"; then
		rc=0
	else
		rc=$?
	fi
	[ "$rc" -eq 1 ] && [ "$(cat "$work/seen")" = "$2" ] &&
		[ "$(cat "$work/kptr")" = "$1" ] && grep -q 'not an ELF64' "$work/out"
}

restores_when_kallsyms_fails() {
	local rc
	printf '2\n' > "$work/kptr"
	mv "$work/kallsyms" "$work/kallsyms.away"
	if run_live_insmod "$work/module" "$work/kptr"; then
		rc=0
	else
		rc=$?
	fi
	mv "$work/kallsyms.away" "$work/kallsyms"
	[ "$rc" -eq 1 ] && [ "$(cat "$work/kptr")" = "2" ] &&
		grep -q 'cannot read /proc/kallsyms' "$work/out"
}

restores_before_a_signal() {
	local rc
	printf '2\n' > "$work/kptr"
	rm -f "$work/seen"
	if AKL_TEST_KPTR_SEEN="$work/seen" AKL_TEST_KPTR_SIGNAL=1 \
		run_live_insmod "$work/module" "$work/kptr"; then
		rc=0
	else
		rc=$?
	fi
	[ "$rc" -eq 143 ] && [ "$(cat "$work/seen")" = "1" ] && [ "$(cat "$work/kptr")" = "2" ]
}

reports_a_failed_restore() {
	local rc
	printf '2\n' > "$work/kptr"
	if AKL_TEST_KPTR_REFUSE=2 run_live_insmod "$work/module" "$work/kptr"; then
		rc=0
	else
		rc=$?
	fi
	[ "$rc" -eq 1 ] && grep -q 'cannot set kptr_restrict back to 2' "$work/out" &&
		! grep -q 'ELF' "$work/out"
}

# The test is the other loader: it holds the lock with the value lowered to 1,
# puts 2 back and unlocks. Ours has to wait, and then lower the value itself.
waits_for_another_loader() {
	local rc=0 pid
	printf '1\n' > "$work/kptr"
	rm -f "$work/seen"
	exec 9<"$work/kptr"
	flock 9
	AKL_TEST_KPTR_SEEN="$work/seen" run_live_insmod "$work/module" "$work/kptr" 9<&- &
	pid=$!
	AKL_TEST_KPTR_SEEN="$work/early" AKL_TEST_LIVE_KALLSYMS="$work/kallsyms" \
		AKL_TEST_KPTR_RESTRICT="$work/kptr" timeout 1 "$loader" insmod "$work/module" "" \
		"$(sha256sum "$work/module" | awk '{print $1}')" >/dev/null 2>&1 9<&- || rc=$?
	printf '2\n' > "$work/kptr"
	flock -u 9
	exec 9<&-
	[ "$rc" -eq 124 ] && [ ! -e "$work/early" ] || { wait "$pid"; return 1; }
	rc=0
	wait "$pid" || rc=$?
	[ "$rc" -eq 1 ] && [ "$(cat "$work/seen")" = "1" ] && [ "$(cat "$work/kptr")" = "2" ]
}

printf 'ffffffc080000000 T printk\n' > "$work/kallsyms"
printf 'not an ELF module\n' > "$work/module"
mkfifo "$work/kptr-fifo"
ln -s "$work/kptr-fifo" "$work/kptr-link"

check "kptr_restrict does not follow a symlink to a FIFO" quick_failure "$work/kptr-link"
check "kptr_restrict refuses a FIFO without blocking" quick_failure "$work/kptr-fifo"
printf '1\n' > "$work/kptr"
check "kptr_restrict stays set after a production-path insmod failure" restores_regular_value
check "a kptr_restrict of 1 is left untouched" leaves_regular_value_untouched
check "a kptr_restrict of 0 is left alone" reads_with 0 0
check "a kptr_restrict of 1 is left alone" reads_with 1 1
check "a kptr_restrict of 2 is 1 only while kallsyms is read" reads_with 2 1
check "a kptr_restrict of 2 is back when kallsyms cannot be read" restores_when_kallsyms_fails
check "a kptr_restrict of 2 is back before a signal ends the loader" restores_before_a_signal
check "a kptr_restrict that cannot be put back stops the load" reports_a_failed_restore
check "a second loader waits until the first has put kptr_restrict back" waits_for_another_loader

printf 'kptr-test: %d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
