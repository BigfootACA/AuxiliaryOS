#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later

set -euo pipefail

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
GRUB_SOURCE="${GRUB_SOURCE:-$TOPDIR/utils/efi-fixtures/grub/upstream}"
GRUB_GNULIB="${GRUB_GNULIB:-$TOPDIR/utils/efi-fixtures/grub/gnulib}"
GRUB_COMMIT=280715ec63a3424f5cf1289302cb4ab4e98768f4
GNULIB_COMMIT=9f48fb992a3d7e96610c4ce8be969cff2d61a01b

fail(){ echo "efi-grub fixture: $*" >&2; exit 1; }

grub_commit="$(git -C "$GRUB_SOURCE" rev-parse HEAD 2>/dev/null)"||
	fail "missing GRUB submodule: $GRUB_SOURCE"
gnulib_commit="$(git -C "$GRUB_GNULIB" rev-parse HEAD 2>/dev/null)"||
	fail "missing gnulib submodule: $GRUB_GNULIB"
[ -f "$GRUB_SOURCE/configure.ac" ]||fail "missing GRUB configure.ac: $GRUB_SOURCE"
[ "$grub_commit" = "$GRUB_COMMIT" ]||
	fail "GRUB submodule is not pinned to $GRUB_COMMIT"
[ "$gnulib_commit" = "$GNULIB_COMMIT" ]||
	fail "gnulib submodule is not pinned to $GNULIB_COMMIT"

bootstrap_needed=0
if [ ! -x "$GRUB_SOURCE/configure" ]||[ ! -f "$GRUB_SOURCE/aclocal.m4" ];then
	bootstrap_needed=1
else
	aclocal_automake="$(sed -n \
		's/.*AM_AUTOMAKE_VERSION(\[\([^]]*\)\]).*/\1/p' \
		"$GRUB_SOURCE/aclocal.m4"|head -n 1)"
	current_automake="$(automake --version|awk 'NR==1 {print $NF}')"
	[ -n "$aclocal_automake" ]&&
		[ "$aclocal_automake" = "$current_automake" ]||
		bootstrap_needed=1
fi
if [ "$bootstrap_needed" = 1 ];then
	(
		cd "$GRUB_SOURCE"
		GNULIB_SRCDIR="$GRUB_GNULIB" ./bootstrap --no-git --skip-po
	)
fi
[ -x "$GRUB_SOURCE/configure" ]||fail "GRUB configure was not generated"
(
	cd "$GRUB_SOURCE"
	python3 gentpl.py Makefile.util.def Makefile.utilgcry.def \
		>Makefile.util.am.new
	if cmp -s Makefile.util.am.new Makefile.util.am;then
		rm Makefile.util.am.new
	else
		mv Makefile.util.am.new Makefile.util.am
	fi
	python3 gentpl.py grub-core/Makefile.core.def grub-core/Makefile.gcry.def \
		>grub-core/Makefile.core.am.new
	if cmp -s grub-core/Makefile.core.am.new grub-core/Makefile.core.am;then
		rm grub-core/Makefile.core.am.new
	else
		mv grub-core/Makefile.core.am.new grub-core/Makefile.core.am
	fi
	automake --gnu Makefile
	automake --gnu grub-core/Makefile
)
echo "efi-grub fixture prepared: GRUB=$GRUB_COMMIT gnulib=$GNULIB_COMMIT"
