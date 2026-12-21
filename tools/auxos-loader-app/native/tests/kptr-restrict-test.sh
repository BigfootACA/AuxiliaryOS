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

printf 'ffffffc080000000 T printk\n' > "$work/kallsyms"
printf 'not an ELF module\n' > "$work/module"
mkfifo "$work/kptr-fifo"
ln -s "$work/kptr-fifo" "$work/kptr-link"

check "kptr_restrict does not follow a symlink to a FIFO" quick_failure "$work/kptr-link"
check "kptr_restrict refuses a FIFO without blocking" quick_failure "$work/kptr-fifo"
printf '1\n' > "$work/kptr"
check "kptr_restrict stays set after a production-path insmod failure" restores_regular_value
check "kptr_restrict is left untouched by the production insmod path" leaves_regular_value_untouched

printf 'kptr-test: %d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
