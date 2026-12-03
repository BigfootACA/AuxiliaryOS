#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Require the half-float regression script to exercise GCC output.

set -eu

[ "$#" -eq 1 ] || {
	echo "usage: $0 OUTPUT" >&2
	exit 2
}
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
output=$(CDPATH= cd -- "$1" && pwd)
mkdir -p "$output"
log="$output/runtime.log"
sh "$root/utils/test-half-float-runtime.sh" "$output/runtime" >"$log" 2>&1
grep -Fq 'GCC x86_64 output is unchanged' "$log" || {
	echo "half-float runtime test did not check GCC x86_64 output" >&2
	cat "$log" >&2
	exit 1
}
echo "half-float runtime test covers GCC x86_64 output"
