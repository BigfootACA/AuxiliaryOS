#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Run against disposable raw super, signed and unsigned vbmeta images.
set -eu
tool=$1
sup=$2
signed=$3
unsigned=$4
key=$5
"$tool" super "$sup" _b add-group install_b 2097152
"$tool" super "$sup" _b add root_b install_b
"$tool" super "$sup" _b resize root_b 1048576
if "$tool" super "$sup" _b resize root_b 4194304; then exit 1; fi
"$tool" super "$sup" _b resize root_b 524288
"$tool" super "$sup" _b resize-group install_b 1048576
"$tool" super "$sup" _b add scratch_b install_b
"$tool" super "$sup" _b remove scratch_b
"$tool" super "$sup" _b add-group empty_b 0
"$tool" super "$sup" _b remove-group empty_b
"$tool" vbmeta "$signed" verify "$key"
test "$("$tool" vbmeta "$signed" rollback)" = \
	"rollback-index location 0 index 37"
"$tool" vbmeta "$unsigned" flags 1
