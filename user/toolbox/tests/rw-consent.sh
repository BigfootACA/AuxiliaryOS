#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -u

root=/tmp/toolbox-rw-consent
mkdir -p "$root/option" "$root/option-ro" "$root/short" "$root/short-ro" \
	"$root/mixed" "$root/reverse" "$root/defaults" || exit 1
failed=0

try_mount(){
	mode=$1
	if [ "$mode" = option ];then
		mount -t fat -o rw /dev/vda2 "$root/option" || {
			echo 'FAIL toolbox -o rw mount'
			return 1
		}
		file=option-rw.txt
		content='option rw wrote data'
	else
		mount -w -t fat /dev/vda2 "$root/short" || {
			echo 'FAIL toolbox -w mount'
			return 1
		}
		file=dash-w.txt
		content='dash w wrote data'
	fi
	if ! printf '%s\n' "$content" > "$root/$mode/$file";then
		echo "FAIL toolbox $mode write reached a read-only mount"
		umount "$root/$mode" || true
		return 1
	fi
	if ! umount "$root/$mode";then
		echo "FAIL toolbox $mode unmount"
		return 1
	fi
	if ! mount -t fat -o ro /dev/vda2 "$root/$mode-ro";then
		echo "FAIL toolbox $mode read-only remount"
		return 1
	fi
	if ! grep -F "$content" "$root/$mode-ro/$file" >/dev/null;then
		echo "FAIL toolbox $mode write was not persisted"
		umount "$root/$mode-ro" || true
		return 1
	fi
	if ! umount "$root/$mode-ro";then
		echo "FAIL toolbox $mode read-only unmount"
		return 1
	fi
	echo "PASS toolbox $mode write persisted"
}

try_mount option || failed=1
try_mount short || failed=1
if ! mount -t fat -o rw,ro /dev/vda2 "$root/mixed";then
	echo 'FAIL toolbox rw,ro mount'
	failed=1
elif printf '%s\n' 'must remain read-only' >"$root/mixed/should-fail";then
	echo 'FAIL toolbox rw,ro unexpectedly allowed a write'
	umount "$root/mixed" || true
	failed=1
elif ! umount "$root/mixed";then
	echo 'FAIL toolbox rw,ro unmount'
	failed=1
else
	echo 'PASS toolbox ro overrides a preceding rw'
fi
if ! mount -t fat -o ro,rw /dev/vda2 "$root/reverse";then
	echo 'FAIL toolbox ro,rw mount'
	failed=1
elif ! printf '%s\n' 'later rw writes data' >"$root/reverse/should-pass";then
	echo 'FAIL toolbox ro,rw did not let the later rw take effect'
	umount "$root/reverse" || true
	failed=1
elif ! umount "$root/reverse";then
	echo 'FAIL toolbox ro,rw unmount'
	failed=1
else
	echo 'PASS toolbox rw overrides a preceding ro'
fi
if ! mount -t fat -o defaults /dev/vda2 "$root/defaults" 2>"$root/defaults.log";then
	echo 'FAIL toolbox defaults mount'
	failed=1
elif ! grep -F 'defaults leaves gated filesystem fat read-only' "$root/defaults.log" >/dev/null;then
	echo 'FAIL toolbox defaults did not warn about a read-only gate'
	umount "$root/defaults" || true
	failed=1
elif ! umount "$root/defaults";then
	echo 'FAIL toolbox defaults unmount'
	failed=1
else
	echo 'PASS toolbox defaults warns about gated read-only behavior'
fi
[ "$failed" -eq 0 ] || exit 1
echo 'toolbox rw consent: -o rw and -w writes persisted'
