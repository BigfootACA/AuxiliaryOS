#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Host checks for the module's list of memory shared with the secure world.
set -u
here=$(cd "$(dirname "$0")" && pwd)
: "${TMPDIR:?TMPDIR must point into the session build directory}"
work=$(mktemp -d "$TMPDIR/shared-test.XXXXXX")
trap 'rm -rf "$work"' EXIT
cc -O2 -Wall -I"$here/kernel-shim" -I"$here/.." -o "$work/shared-test" "$here/shared-test.c" || exit 1
"$work/shared-test"
