#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Run against disposable raw super, signed and unsigned vbmeta images.
tool=$1
sup=$2
signed=$3
unsigned=$4
key=$5
super_before="$sup.before"
signed_before="$signed.before"
"$tool" super "$sup" _b add-group install_b 2097152 || exit 1
"$tool" super "$sup" _b add root_b install_b || exit 1
"$tool" super "$sup" _b resize root_b 1048576 || exit 1
cp "$sup" "$super_before" || exit 1
if "$tool" super "$sup" _b resize root_b 4194304; then exit 1; fi
if "$tool" super "$sup" _b add persist install_b; then exit 1; fi
cmp "$sup" "$super_before" || exit 1
rm "$super_before" || exit 1
malformed="$sup.malformed"
truncate -s 1048576 "$malformed" || exit 1
dd if="$sup" of="$malformed" bs=65536 count=4 conv=notrunc 2>/dev/null || exit 1
printf '\377' | dd of="$malformed" bs=1 seek=12300 conv=notrunc 2>/dev/null || exit 1
printf '\377' | dd of="$malformed" bs=1 seek=143372 conv=notrunc 2>/dev/null || exit 1
if "$tool" super "$malformed" _a list; then exit 1; fi
rm "$malformed" || exit 1
"$tool" super "$sup" _b resize root_b 524288 || exit 1
"$tool" super "$sup" _b resize-group install_b 1048576 || exit 1
"$tool" super "$sup" _b add scratch_b install_b || exit 1
"$tool" super "$sup" _b remove scratch_b || exit 1
"$tool" super "$sup" _b add-group empty_b 0 || exit 1
"$tool" super "$sup" _b remove-group empty_b || exit 1
"$tool" vbmeta "$signed" verify "$key" || exit 1
cp "$signed" "$signed_before" || exit 1
if "$tool" vbmeta "$signed" flags 1; then exit 1; fi
cmp "$signed" "$signed_before" || exit 1
rm "$signed_before" || exit 1
broken="$unsigned.truncated"
dd if="$signed" of="$broken" bs=1 count=257 2>/dev/null || exit 1
if "$tool" vbmeta "$broken" verify "$key"; then exit 1; fi
rm "$broken" || exit 1
rollback=$("$tool" vbmeta "$signed" rollback) || exit 1
test "$rollback" = "rollback-index location 0 index 37" || exit 1
"$tool" vbmeta "$unsigned" flags 1
