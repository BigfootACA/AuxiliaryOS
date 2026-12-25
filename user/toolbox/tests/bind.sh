#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -u

root=/tmp/toolbox-bind
failed=0

check(){
	what=$1
	shift
	if "$@";then
		echo "PASS toolbox $what"
	else
		echo "FAIL toolbox $what"
		failed=1
	fi
}

refuses(){
	! "$@" 2>/dev/null
}

can_write(){
	echo data 2>/dev/null >"$1/written"
}

mkdir -p "$root/source" "$root/plain" "$root/recursive" "$root/readonly" "$root/option" \
	"$root/table" || exit 1
mount -t tmpfs none "$root/source" || exit 1
echo top >"$root/source/file"
mkdir "$root/source/inner" || exit 1
mount -t tmpfs none "$root/source/inner" || exit 1
echo below >"$root/source/inner/file"

check 'mount --bind' mount --bind "$root/source" "$root/plain"
check 'the bind shows its source' grep -q top "$root/plain/file"
check 'the bind can be written' can_write "$root/plain"
check 'the source has what was written' test -f "$root/source/written"
check '--bind leaves out what is mounted below' test ! -e "$root/plain/inner/file"
check 'a second bind on one place is refused' refuses mount --bind "$root/source" "$root/plain"

check 'mount --rbind' mount --rbind "$root/source" "$root/recursive"
check '--rbind takes along what is mounted below' grep -q below "$root/recursive/inner/file"

check 'mount --bind -o ro' mount --bind -o ro "$root/source" "$root/readonly"
check 'the read-only bind shows its source' grep -q top "$root/readonly/file"
check 'the read-only bind cannot be written' refuses can_write "$root/readonly"
check 'its source still can' can_write "$root/source"

check 'mount -o bind' mount -o bind,nosuid "$root/source" "$root/option"
check 'the options on a bind are in the table' \
	sh -c "mount | grep ' on $root/option ' | grep -q nosuid"

echo "$root/source $root/table none bind,ro 0 0" >"$root/fstab"
check 'a bind from a table' mount -a -T "$root/fstab"
check 'with its options' refuses can_write "$root/table"

check 'a source that is not there is refused' refuses mount --bind "$root/none" "$root/plain"
check 'mount --move is still refused' refuses mount --move "$root/plain" "$root/option"

for name in table option readonly recursive/inner recursive plain source/inner source;do
	check "umount $name" umount "$root/$name"
done
rm -r "$root"
[ "$failed" -eq 0 ] || exit 1
echo 'toolbox bind: all checks passed'
