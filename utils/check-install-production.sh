#!/bin/sh
set -eu

build=${1:?usage: check-install-production.sh BUILD_DIR}
root=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -r "$tmp"' EXIT

${CC:-cc} -E -P -x c -I"$root/include" -I"$root/user/libinstall" \
	"$root/user/libinstall/writer.h" >"$tmp/header"
nm -D "$build/user/libinstall.so" >"$tmp/symbols"
strings "$build/user/ktools.stripped.elf" "$build/user/libinstall.stripped.so" >"$tmp/strings"
grep -q 'install_writer_run' "$tmp/symbols"
grep -q 'write-image: source sha256=' "$tmp/strings"
if grep -E 'test_unallocated|dry_run|hash_only|install_writer_test_|test-unallocated-|^hash-only$|test range validated|bad GPT header CRC' \
	"$tmp/header" "$tmp/symbols" "$tmp/strings";then
	exit 1
fi
echo "PASS: production writer API, symbols and strings"
