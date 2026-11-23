#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -u
tool="$1"
missing="$(mktemp -u)"
failed=0
long="$(printf 'a%.0s' $(seq 2048))"
edge="$(printf 'a%.0s' $(seq 2047))"
expect(){
	local status="$1" reason="$2" name="$3" output code
	output="$("$tool" --board "$name" "$missing" "$missing" "$missing" 2>&1)"
	code=$?
	if [ "$code" != "$status" ] || [[ "$output" != *"$reason"* ]];then
		echo "FAIL: --board of ${#name} bytes: exit $code, wanted $status with '$reason'"
		failed=1
	fi
}
expect 2 "empty" ""
expect 2 "invalid char" "vendor model"
expect 2 "invalid char" "vendor/model"
expect 2 "invalid char" '"vendor,model"'
expect 2 "invalid char" "vendor=model"
expect 2 "overlong (2048 bytes)" "$long"
expect 1 "cannot read input" "vendor,model"
expect 1 "cannot read input" "vendor.name_1+2-x"
expect 1 "cannot read input" "$edge"
[ "$failed" = 0 ] && echo "PASS: smbios-from-dt validates --board like board="
exit "$failed"
