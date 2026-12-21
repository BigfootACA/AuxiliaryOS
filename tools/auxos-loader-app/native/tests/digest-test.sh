#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Test digest.c directly against a selected native source tree.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
native=${1:-$(cd "$here/.." && pwd)}
native=$(cd "$native" && pwd)
top=$(cd "$native/../../.." && pwd)
mbedtls="$top/libs/mbedtls"
: "${TMPDIR:?TMPDIR must point into the session build directory}"
work=$(mktemp -d "$TMPDIR/akl-digest.XXXXXX")
trap 'rm -rf "$work"' EXIT

cc -O2 -Wall -I"$native" -I"$mbedtls/upstream/include" -I"$mbedtls/config/include" \
	-DMBEDTLS_CONFIG_FILE=\"mbedtls/mbedtls_config.h\" \
	-o "$work/digest-test" "$here/digest-test.c" "$native/digest.c" \
	"$mbedtls/upstream/library/sha256.c" \
	"$mbedtls/upstream/library/platform_util.c" \
	"$mbedtls/upstream/library/platform.c"
"$work/digest-test"
