#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu

topdir=${1:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}
bad=0

report(){
	echo "$*" >&2
	bad=1
}

for file in network.c netdev.c;do
	[ ! -e "$topdir/user/esysmgr/$file" ]||report "user/esysmgr/$file still exists"
done

if hits=$(grep -RInE 'UNIT_(NETWORK|NETDEV)|/kernel/network' \
	"$topdir/user/esysmgr" 2>/dev/null);then
	report "esysmgr still owns network configuration:"
	printf '%s\n' "$hits" >&2
fi

if hits=$(grep -RInE '^[[:space:]]*type:[[:space:]]*(network|netdev)([[:space:]]|$)' \
	"$topdir/user/esysmgr/units" 2>/dev/null);then
	report "legacy network test units still exist:"
	printf '%s\n' "$hits" >&2
fi

[ "$bad" = 0 ]||exit 1
echo "esysmgr leaves all network ownership to netd"
