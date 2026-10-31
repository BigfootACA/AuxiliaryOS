#!/bin/bash
set -euo pipefail

archive=${1:?test initramfs cpio path required}
entries=$(cpio -it --quiet < "$archive")

if grep -qx 'usr/bin/confd' <<<"$entries";then
	echo "test initramfs shadows the trusted /usr/bin/confd KIFS alias" >&2
	exit 1
fi
grep -qx 'usr/bin/confd-test' <<<"$entries"
