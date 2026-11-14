#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu

self=0
case ${1:-} in
--self-test)self=1;topdir=;;
'')topdir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd);;
*)topdir=$1;;
esac

repo=0
if [ "$self" = 0 ]&&git -C "$topdir" rev-parse --is-inside-work-tree \
		>/dev/null 2>&1;then
	repo=1
fi

bad=0

report(){
	echo "$*" >&2
	bad=1
}

# tracked files of a kind, or every file of a self-test tree
files(){
	if [ "$repo" = 1 ];then
		case $1 in
		source)git -C "$topdir" ls-files -- '*.c' '*.h' '*esysmgr*';;
		unit)git -C "$topdir" ls-files -- '*.yaml' '*.yml' '*.json' \
			'*.jsn' '*esysmgr*'|while IFS= read -r file;do
			case $file in
			*/units/*|*esysmgr*|*/units.*|units.*)
				printf '%s\n' "$file";;
			esac
		done;;
		*)git -C "$topdir" ls-files -- .;;
		esac
	else
		case $1 in
		source)
			find "$topdir" \
				-type d \( -name .git -o -name libs -o -name 'build-*' \
				-o -name .cache \) -prune -o \
				-type f \( -name '*.c' -o -name '*.h' -o -name '*esysmgr*' \) \
				-print|sed "s|^$topdir/||";;
		unit)
			find "$topdir" \
				-type d \( -name .git -o -name libs -o -name 'build-*' \
				-o -name .cache \) -prune -o -type f -print|
				sed "s|^$topdir/||"|while IFS= read -r file;do
				case $file in
				*/units/*|*esysmgr*|*/units.*|units.*)
					printf '%s\n' "$file";;
				esac
			done;;
		*)
			find "$topdir" \
				-type d \( -name .git -o -name libs -o -name 'build-*' \
				-o -name .cache \) -prune -o -type f -print|
				sed "s|^$topdir/||";;
		esac
	fi
}

scan_files(){
	pattern=$1
	kind=$2
	skip_network=$3
	if [ "$repo" = 0 ];then
		list=$(mktemp)
		files "$kind"|while IFS= read -r file;do
			[ "$file" != utils/check-esysmgr-network-ownership.sh ]||continue
			if [ "$kind" = source ];then
				case $file in
				*.c|*.h|*esysmgr*) ;;
				*)continue;;
				esac
			elif [ "$kind" = unit ];then
				case $file in
				*/units/*|*esysmgr*|*/units.*|units.*) ;;
				*)continue;;
				esac
			fi
			if [ "$skip_network" = 1 ];then
				case $file in
				kernel/network/*|kernel/tests/*|user/ktest/link.c|user/nettools/*)continue;;
				esac
			fi
			printf '%s\n' "$file"
		done >"$list"
		(cd "$topdir"&&xargs -r -d '\n' -n 100 grep -nI -E "$pattern") <"$list" 2>/dev/null||true
		rm -f "$list"
		return
	fi
	while IFS= read -r file;do
		[ "$file" != utils/check-esysmgr-network-ownership.sh ]||continue
		if [ "$kind" = source ];then
			case $file in
			*.c|*.h|*esysmgr*) ;;
			*)continue;;
			esac
		fi
		if [ "$kind" = unit ];then
			case $file in
			*/units/*|*esysmgr*|*/units.*|units.*) ;;
			*)continue;;
			esac
		fi
		if [ "$skip_network" = 1 ];then
			case $file in
			kernel/network/*|kernel/tests/*|user/ktest/link.c|user/nettools/*)continue;;
			esac
		fi
		if hits=$(grep -nI -E "$pattern" "$topdir/$file" 2>/dev/null);then
			printf '%s\n' "$hits"|sed "s|^|$file:|"
		fi
	done <<EOF
$(files "$kind")
EOF
}

scan(){
	pattern=$1
	kind=$2
	skip_network=${3:-0}
	if [ "$repo" = 1 ];then
		case $kind in
		source)
			if [ "$skip_network" = 1 ];then
				git -C "$topdir" -c grep.threads=4 grep -nI -E "$pattern" -- \
					'*.c' '*.h' '*esysmgr*' ':!kernel/network' \
					':!kernel/tests' \
					':!user/ktest/link.c' ':!user/nettools' \
					':!utils/check-esysmgr-network-ownership.sh' \
					2>/dev/null||true
			else
				git -C "$topdir" -c grep.threads=4 grep -nI -E "$pattern" -- \
					'*.c' '*.h' '*esysmgr*' \
					':!utils/check-esysmgr-network-ownership.sh' \
					2>/dev/null||true
			fi;;
		unit)scan_files "$pattern" unit 0;;
		*)git -C "$topdir" -c grep.threads=4 grep -nI -E "$pattern" -- . \
			2>/dev/null||true;;
		esac
	else
		scan_files "$pattern" "$kind" "$skip_network"
	fi
}

check(){
	for file in network.c netdev.c;do
		[ ! -e "$topdir/user/esysmgr/$file" ]||
			report "user/esysmgr/$file still exists"
	done

	symbols='(^|[^A-Za-z0-9_])(UNIT_(NETWORK|NETDEV)'
	symbols=$symbols'|bus_netd_[A-Za-z0-9_]*|net_uses|netdev_uses'
	symbols=$symbols'|network_ops|netdev_ops)([^A-Za-z0-9_]|$)'
	hits=$(scan "$symbols" source)
	if [ -n "$hits" ];then
		report "removed network unit symbols remain:"
		printf '%s\n' "$hits" >&2
	fi

	hits=$(scan '/kernel/network' source 1)
	if [ -n "$hits" ];then
		report "removed kernel network access remains:"
		printf '%s\n' "$hits" >&2
	fi

	type='^[[:space:]]*type:[[:space:]]*(network|netdev)([[:space:]]|$)'
	hits=$(scan "$type" unit)
	if [ -n "$hits" ];then
		report "legacy network unit types remain:"
		printf '%s\n' "$hits" >&2
	fi

	hits=$(scan '^[[:space:]]*(network|netdev):' unit)
	if [ -n "$hits" ];then
		report "legacy network or netdev sections remain:"
		printf '%s\n' "$hits" >&2
	fi

	hits=$(scan 'description:.*child managers' unit)
	if [ -n "$hits" ];then
		report "stale netd child-manager wording remains:"
		printf '%s\n' "$hits" >&2
	fi

	[ "$bad" = 0 ]||exit 1
	echo "esysmgr leaves all network ownership to netd"
}

self_test(){
	script=$(CDPATH= cd -- "$(dirname -- "$0")"&&pwd)/$(basename -- "$0")
	tmp=$(mktemp -d)
	trap 'rm -rf "$tmp"' EXIT HUP INT TERM
	tree=$tmp/tree
	reset(){
		rm -rf "$tree"
		mkdir -p "$tree"
	}
	expect_ok(){
		reset
		if ! "$script" "$tree" >"$tmp/out" 2>&1;then
			echo "self test: a clean tree was rejected" >&2
			cat "$tmp/out" >&2
			exit 1
		fi
	}
	expect_fail(){
		name=$1
		file=$2
		text=$3
		want=$4
		reset
		mkdir -p "$tree/$(dirname "$file")"
		printf '%b' "$text" >"$tree/$file"
		if "$script" "$tree" >"$tmp/out" 2>&1;then
			echo "self test $name: the checker accepted it" >&2
			exit 1
		fi
		if ! grep -Fq "$want" "$tmp/out";then
			echo "self test $name: wrong report" >&2
			cat "$tmp/out" >&2
			exit 1
		fi
	}

	expect_ok
	mkdir -p "$tree/kernel/tests/drivers"
	printf '%s\n' 'ipcbus_kproperty_get("/kernel/network/vsock");' \
		>"$tree/kernel/tests/drivers/ipcbus-vsock-selftest.c"
	if ! "$script" "$tree" >"$tmp/out" 2>&1;then
		echo "self test kernel-network: a kernel test probe was rejected" >&2
		cat "$tmp/out" >&2
		exit 1
	fi
	expect_fail network-backend user/esysmgr/network.c 'int legacy;\n' \
		'user/esysmgr/network.c still exists'
	expect_fail netdev-backend user/esysmgr/netdev.c 'int legacy;\n' \
		'user/esysmgr/netdev.c still exists'
	for symbol in UNIT_NETWORK UNIT_NETDEV bus_netd_profile_set net_uses \
			netdev_uses network_ops netdev_ops;do
		expect_fail "symbol-$symbol" user/elsewhere/legacy.c "$symbol\n" \
			'removed network unit symbols remain'
	done
	expect_fail kernel-network user/elsewhere/legacy.c \
		'#define LEGACY "/kernel/network"\n' \
		'removed kernel network access remains'
	expect_fail type-network config/units/test-network.yaml \
		'name: test\ntype: network\n' 'legacy network unit types remain'
	expect_fail type-netdev config/units/test-netdev.yaml \
		'name: test\ntype: netdev\n' 'legacy network unit types remain'
	expect_fail type-network-conf config/esysmgr/legacy.conf \
		'type: network\n' 'legacy network unit types remain'
	expect_fail type-network-list config/units.yaml \
		'units:\n- name: test\ntype: netdev\n' \
		'legacy network unit types remain'
	expect_fail section-network config/units/test-network.yaml \
		'name: test\ntype: group\nnetwork:\n  interface: eth0\n' \
		'legacy network or netdev sections remain'
	expect_fail section-netdev config/units/test-netdev.yaml \
		'name: test\ntype: group\nnetdev:\n  name: test0\n' \
		'legacy network or netdev sections remain'
	expect_fail section-network-conf config/esysmgr/legacy.conf \
		'network:\n  interface: eth0\n' \
		'legacy network or netdev sections remain'
	expect_fail child-manager user/esysmgr/units/netd.yaml \
		'name: netd\ndescription: policy and child managers\n' \
		'stale netd child-manager wording remains'
	echo "network ownership checker self test passed"
}

if [ "$self" = 1 ];then
	self_test
else
	check
fi
