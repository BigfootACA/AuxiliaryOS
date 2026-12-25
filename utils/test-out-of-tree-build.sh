#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
TOPDIR_REAL="$(realpath -m -- "$TOPDIR")"
TOPDIR="$TOPDIR_REAL"
ARCH="${ARCH:-arm64}"
JOBS="${JOBS:-8}"
FULL="${OUT_OF_TREE_FULL:-0}"

case "$ARCH" in
	arm64)
		CONFIG="${CONFIG:-full_defconfig}"
		KERNEL_FIRST=kernel/arch/arm64/cpu/features.c
		KERNEL_SECOND=kernel/arch/arm64/cpu/hwcap.c
		;;
	x86_64)
		CONFIG="${CONFIG:-x86_64_defconfig}"
		KERNEL_FIRST=kernel/arch/x86_64/acpi.c
		KERNEL_SECOND=kernel/arch/x86_64/cpu.c
		;;
	arm)
		CONFIG="${CONFIG:-full_defconfig}"
		KERNEL_FIRST=kernel/arch/arm/cpu/mm.c
		KERNEL_SECOND=kernel/arch/arm/cpu/setup.c
		;;
	*)
		echo "out-of-tree selftest: SKIP unsupported ARCH=$ARCH"
		exit 0
		;;
esac

fail(){
	echo "out-of-tree selftest: $*" >&2
	exit 1
}

case "$JOBS" in
	''|*[!0-9]*)echo "invalid JOBS: $JOBS" >&2; exit 2;;
esac
[ "$JOBS" -ge 1 ]||{ echo "invalid JOBS: $JOBS" >&2; exit 2; }

WORK_ROOT=
BG_PIDS=
cleanup(){
	for pid in ${BG_PIDS:-};do
		kill "$pid" 2>/dev/null || true
		wait "$pid" 2>/dev/null || true
	done
	[ -z "$WORK_ROOT" ]||find "$WORK_ROOT" -depth -delete 2>/dev/null || true
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

BASE="${OUT_OF_TREE_WORK:-}"
if [ -z "$BASE" ];then
	if [ -n "${O:-}" ]&&[ "$(realpath -m -- "$O")" != "$(realpath -m -- "$TOPDIR")" ];then
		BASE="$O"
	else
		BASE="$TOPDIR/../build-local"
	fi
fi
BASE_REAL=$(realpath -m -- "$BASE")
case "$BASE_REAL" in
	"$TOPDIR_REAL"|"$TOPDIR_REAL"/*)fail "OUT_OF_TREE_WORK must be outside the source tree";;
esac
[ -d "$BASE_REAL" ]||mkdir -p "$BASE_REAL"||fail "cannot create work parent: $BASE_REAL"

WORK_ROOT=$(mktemp -d "$BASE_REAL/oot-selftest.XXXXXX") ||
	fail "cannot create a fresh work directory under $BASE_REAL"
O="$WORK_ROOT/out"
WORK="$O/.work"
mkdir -p "$WORK/cwd"

snapshot_status(){
	git -C "$TOPDIR" status --porcelain=v1 --ignored --untracked-files=all \
		--ignore-submodules=none -- . ':(exclude)agents'
}

snapshot_submodules(){
	find "$TOPDIR/libs" -name .git -print | LC_ALL=C sort |
	while IFS= read -r gitfile;do
		dir=${gitfile%/.git}
		[ -d "$dir" ]||continue
		printf 'SUB %s\n' "$dir"
		git -C "$dir" status --porcelain=v1 --ignored --untracked-files=all
		find "$dir" -name .git -prune -o -printf '%y %P -> %l\n' |
			LC_ALL=C sort
	done
}

snapshot_tree(){
	find "$TOPDIR" -name .git -prune -o -path "$TOPDIR/agents" -prune \
		-o -printf '%y %P -> %l\n' | LC_ALL=C sort
}

snapshot_aliases(){
	for name in kernel.kern kernel.elf kernel.gz initramfs.cpio \
		test-initramfs.cpio compile_commands.json device.dtb kernel.itb;do
		[ -e "$TOPDIR/$name" ]||[ -L "$TOPDIR/$name" ]||continue
		ls -ld "$TOPDIR/$name"
	done
}

show_build_errors(){
	grep -n -i -B2 -A10 -E 'error:|Error [0-9]|No rule to make|refusing|undefined reference|internal compiler' "$1" | tail -100 || true
	tail -30 "$1"
}

check_unchanged(){
	snapshot_status >"$WORK/status.after"
	cmp -s "$WORK/status.before" "$WORK/status.after" ||
		fail "git status changed after $1"
	snapshot_submodules >"$WORK/submodules.after"
	cmp -s "$WORK/submodules.before" "$WORK/submodules.after" ||
		fail "submodule state changed after $1"
	snapshot_tree >"$WORK/tree.after"
	cmp -s "$WORK/tree.before" "$WORK/tree.after" ||
		fail "source tree changed after $1"
	snapshot_aliases >"$WORK/aliases.after"
	cmp -s "$WORK/aliases.before" "$WORK/aliases.after" ||
		fail "source-root aliases changed after $1"
}

require_o(){
	for path in "$@";do
		[ -f "$O/$path" ]||fail "missing O output: $path"
	done
}

snapshot_status >"$WORK/status.before"
snapshot_submodules >"$WORK/submodules.before"
snapshot_tree >"$WORK/tree.before"
snapshot_aliases >"$WORK/aliases.before"

echo "out-of-tree selftest: $ARCH $CONFIG O=$O"
make -C "$TOPDIR" O="$O" ARCH="$ARCH" "$CONFIG" >"$WORK/config.log" 2>&1 ||
	{ tail -30 "$WORK/config.log"; fail "configuration failed"; }
check_unchanged "configuration"

case "$ARCH" in
arm|arm64)
	make -C "$TOPDIR" O="$O" ARCH="$ARCH" -n device.dtb \
		>"$WORK/device-alias.log" 2>&1 ||
		{ tail -30 "$WORK/device-alias.log"; fail "device.dtb dry run failed"; }
	grep -Fq "$O/device.dtb" "$WORK/device-alias.log" ||
		fail "device.dtb dry run did not plan the O output"
	! grep -Fq 'ln -s' "$WORK/device-alias.log" ||
		fail "external O still creates device.dtb alias"
	;;
esac

(
	cd "$WORK/cwd"
	make -C "$TOPDIR" O="$O" ARCH="$ARCH" -j"$JOBS" \
		"$O/${KERNEL_FIRST}.o" "$O/${KERNEL_SECOND}.o"
) >"$WORK/kernel.log" 2>&1 ||
	{ tail -30 "$WORK/kernel.log"; fail "kernel single-object build failed"; }
require_o "${KERNEL_FIRST}.o" "${KERNEL_SECOND}.o"
check_unchanged "kernel single-object build"

make -C "$TOPDIR" O="$O" ARCH="$ARCH" -j"$JOBS" \
	libs/acpica/upstream/source/components/tables/tbinstal.c.o \
	libs/libzip/upstream/lib/zip_add.c.o \
	libs/monocypher/upstream/src/monocypher.c.o >"$WORK/libs.log" 2>&1 ||
	{ tail -30 "$WORK/libs.log"; fail "bare libs object redirect failed"; }
require_o libs/acpica/upstream/source/components/tables/tbinstal.c.o \
	libs/libzip/upstream/lib/zip_add.c.o \
	libs/monocypher/upstream/src/monocypher.c.o
check_unchanged "bare libs objects"

if make -C "$TOPDIR" O="$O" ARCH="$ARCH" -n all \
	target-libs-acpica="$TOPDIR/libs/acpica/upstream/source/components/tables/tbinstal.c.o" \
	>"$WORK/stray.log" 2>&1;then
	fail "a source-tree leaf object passed the libs output guard"
fi
grep -q 'generated targets must stay under O' "$WORK/stray.log" ||
	fail "leaf object guard failed without the expected diagnostic"

if make -C "$TOPDIR" O="$O" ARCH="$ARCH" -j"$JOBS" \
	libs/monocypher/upstream/src/monocypher.o >"$WORK/negative.log" 2>&1;then
	fail "bare .o target bypassed the out-of-tree guard"
fi
[ ! -e "$TOPDIR/libs/monocypher/upstream/src/monocypher.o" ]||
	fail "negative target wrote into the source tree"

sentinel="$WORK_ROOT/sentinel"
mkdir -p "$sentinel"
safe_c="libs/$(realpath -m --relative-to="$TOPDIR/libs" "$sentinel/evil.c")"
if make -C "$TOPDIR" O="$O" ARCH="$ARCH" "$safe_c" \
	>"$WORK/source-c.log" 2>&1;then
	fail "a test-owned source-tree C target succeeded"
fi
[ ! -e "$sentinel/evil.c" ]||fail "source-tree C guard wrote into the test sentinel"

safe_gz="$O/../sentinel/evil.gz"
printf 'keep\n' >"$sentinel/evil"
if make -C "$TOPDIR" O="$O" ARCH="$ARCH" "$safe_gz" \
	>"$WORK/source-gz.log" 2>&1;then
	fail "a test-owned source-tree gzip target succeeded"
fi
[ ! -e "$sentinel/evil.gz" ]||fail "gzip guard wrote into the test sentinel"

bad="$O/../sentinel/evil.a"
if make -C "$TOPDIR" O="$O" ARCH="$ARCH" "$bad" >"$WORK/escape.log" 2>&1;then
	fail "an O/../ archive escaped the output guard"
fi
[ ! -e "$sentinel/evil.a" ]||fail "O/../ archive wrote into the test sentinel"

make -C "$TOPDIR" O="$O" ARCH="$ARCH" -j"$JOBS" "$O/libs/builtin.a" \
	>"$WORK/libs-archive.log" 2>&1 ||
	{ tail -30 "$WORK/libs-archive.log"; fail "libs archive build failed"; }
require_o libs/builtin.a
check_unchanged "libs archive"

make -C "$TOPDIR" O="$O" ARCH="$ARCH" -j"$JOBS" \
	libs/monocypher/builtin.a >"$WORK/known-archive.log" 2>&1 ||
	{ tail -30 "$WORK/known-archive.log"; fail "declared non-top archive build failed"; }
[ -f "$O/libs/monocypher/builtin.a" ]||fail "declared non-top archive missing"
if make -C "$TOPDIR" O="$O" ARCH="$ARCH" libs/unknown-archive.a \
	>"$WORK/unknown-archive.log" 2>&1;then
	fail "undeclared bare archive target succeeded"
fi
[ ! -e "$O/libs/unknown-archive.a" ]||fail "undeclared bare archive was created"
if [ "$ARCH" = arm64 ];then
	if ! make -C "$TOPDIR" O="$O" ARCH="$ARCH" -n \
		libs/optimized-routines/string/builtin.a \
		>"$WORK/declared-archive-alias.log" 2>&1;then
		tail -30 "$WORK/declared-archive-alias.log"
		fail "declared archive alias did not redirect"
	fi
	grep -Fq "$O/libs/optimized-routines/string/builtin.a" \
		"$WORK/declared-archive-alias.log" ||
		fail "declared archive alias did not target O"
fi
check_unchanged "known and unknown bare archives"

OMIX="$WORK_ROOT/outmix"
make -C "$TOPDIR" O="$OMIX" ARCH="$ARCH" "$CONFIG" >"$WORK/config-mix.log" 2>&1 ||
	{ tail -30 "$WORK/config-mix.log"; fail "mix O configuration failed"; }
find "$OMIX/libs/builtin.a" "$OMIX/libs/acpica/builtin.a" \
	"$OMIX/libs/acpica/upstream/source/components/tables/tbinstal.c.o" \
	-delete 2>/dev/null || true
make -C "$TOPDIR" O="$OMIX" ARCH="$ARCH" -j"$JOBS" \
	libs/acpica/upstream/source/components/tables/tbinstal.c.o \
	"$OMIX/libs/builtin.a" >"$WORK/mixed.log" 2>&1 ||
	{ tail -30 "$WORK/mixed.log"; fail "mixed bare and archive build failed"; }
[ -f "$OMIX/libs/acpica/upstream/source/components/tables/tbinstal.c.o" ]||
	fail "mixed build did not create the ACPICA leaf object"
[ -f "$OMIX/libs/builtin.a" ]||fail "mixed build did not create libs archive"
[ "$(grep -c 'CC.*tbinstal.c.o' "$WORK/mixed.log")" = 1 ]||
	fail "mixed build compiled the ACPICA leaf more than once"
ar t "$OMIX/libs/acpica/builtin.a" | grep -q tbinstal.c.o ||
	fail "mixed build archive does not contain the ACPICA leaf"
check_unchanged "mixed bare and archive"

acpica_leaf="$OMIX/libs/acpica/upstream/source/components/tables/tbinstal.c.o"
acpica_archive="$OMIX/libs/acpica/builtin.a"
find "$acpica_leaf" -delete
make -C "$TOPDIR" O="$OMIX" ARCH="$ARCH" "$acpica_archive" \
	>"$WORK/missing-member.log" 2>&1 ||
	{ tail -30 "$WORK/missing-member.log"; fail "missing archive member rebuild failed"; }
[ -f "$acpica_leaf" ]||fail "missing archive member was not rebuilt"
ar t "$acpica_archive" | grep -q tbinstal.c.o ||
	fail "rebuilt archive does not contain the restored member"
check_unchanged "missing archive member"

printf 'keep-generated\n' >"$sentinel/generated"
zip_generated="$O/libs/libzip/zip_err_str.c"
mkdir -p "$(dirname "$zip_generated")"
find "$zip_generated" -delete 2>/dev/null || true
ln -sfn "$sentinel/generated" "$zip_generated"
[ -L "$zip_generated" ]||fail "could not create libzip sidecar symlink"
if make -C "$TOPDIR" O="$O" ARCH="$ARCH" -B "$zip_generated" \
	>"$WORK/generated-sidecar.log" 2>&1;then
	fail "libzip generated C accepted an outside symlink"
fi
[ "$(cat "$sentinel/generated")" = keep-generated ]||
	fail "libzip generated C wrote through an outside symlink"
find "$zip_generated" -delete
[ ! -e "$zip_generated" ]&&[ ! -L "$zip_generated" ]||
	fail "libzip generated C sidecar symlink was not removed"
check_unchanged "libzip generated C sidecar"

O2="$(cd "$WORK_ROOT" && pwd)/out2"
O3="$(cd "$WORK_ROOT" && pwd)/out3"
for dir in "$O2" "$O3";do
	dirlog="$WORK/config-$(basename "$dir").log"
	make -C "$TOPDIR" O="$dir" ARCH="$ARCH" "$CONFIG" \
		>"$dirlog" 2>&1 ||
		{ tail -30 "$dirlog"; fail "O configuration failed: $dir"; }
	find "$dir/libs/builtin.a" "$dir/${KERNEL_FIRST}.o" -delete 2>/dev/null || true
done
(
	cd "$WORK/cwd"
	make -C "$TOPDIR" O="$O2" ARCH="$ARCH" -j"$JOBS" \
		"$O2/libs/builtin.a" "$O2/${KERNEL_FIRST}.o"
) >"$WORK/two-o-1.log" 2>&1 & p1=$!
(
	cd "$WORK/cwd"
	make -C "$TOPDIR" O="$O3" ARCH="$ARCH" -j"$JOBS" \
		"$O3/libs/builtin.a" "$O3/${KERNEL_FIRST}.o"
) >"$WORK/two-o-2.log" 2>&1 & p2=$!
BG_PIDS="$p1 $p2"
wait "$p1"||{ tail -30 "$WORK/two-o-1.log"; fail "first concurrent O build failed"; }
wait "$p2"||{ tail -30 "$WORK/two-o-2.log"; fail "second concurrent O build failed"; }
BG_PIDS=
for dir in "$O2" "$O3";do
	[ -f "$dir/libs/builtin.a" ]||fail "missing libs archive in $dir"
	[ -f "$dir/${KERNEL_FIRST}.o" ]||fail "missing kernel object in $dir"
done
check_unchanged "two fresh concurrent O builds"

make -C "$TOPDIR" O="$O2" ARCH="$ARCH" -j"$JOBS" \
	"$O2/libs/builtin.a" "$O2/${KERNEL_FIRST}.o" >"$WORK/warm.log" 2>&1 ||
	{ tail -30 "$WORK/warm.log"; fail "warm incremental rebuild failed"; }
sleep 1
mtime1=$(stat -c %Y "$O2/${KERNEL_FIRST}.o")
amtime1=$(stat -c %Y "$O2/libs/builtin.a")
sleep 1
make -C "$TOPDIR" O="$O2" ARCH="$ARCH" -j"$JOBS" \
	"$O2/libs/builtin.a" "$O2/${KERNEL_FIRST}.o" >"$WORK/incremental.log" 2>&1 ||
	{ tail -30 "$WORK/incremental.log"; fail "incremental rebuild failed"; }
mtime2=$(stat -c %Y "$O2/${KERNEL_FIRST}.o")
amtime2=$(stat -c %Y "$O2/libs/builtin.a")
[ "$mtime1" = "$mtime2" ]||fail "kernel object was rebuilt without a source change"
[ "$amtime1" = "$amtime2" ]||fail "libs archive was rebuilt without a source change"
check_unchanged "same-O incremental rebuild"

# A header named by one depfile: changed, then deleted, it rebuilds that object only.
obj="$O2/${KERNEL_FIRST}.o"
other="$O2/dep-other.h"
probe="$O2/dep-probe.h"
build_obj(){
	make -C "$TOPDIR" O="$O2" ARCH="$ARCH" -j"$JOBS" "$O2/libs/builtin.a" "$obj" \
		>"$WORK/depend-$1.log" 2>&1 ||
		{ tail -30 "$WORK/depend-$1.log"; fail "dependency rebuild failed: $1"; }
}
stamp(){
	stat -c %y "$obj"
}
build_obj merged
merged=$(stat -c '%y %i' "$O2/.deps.mk")
build_obj unchanged
[ "$(stat -c '%y %i' "$O2/.deps.mk")" = "$merged" ]||fail "merged dependencies were rewritten without a change"
: >"$probe"
: >"$other"
printf '%s: %s\n%s:\n' "$obj" "$probe" "$probe" >>"${obj%.o}.d"
touch "$obj"
before=$(stamp)
build_obj untouched
[ "$(stamp)" = "$before" ]||fail "object rebuilt although its new header is older"
grep -Fq "$probe" "$O2/.deps.mk"||fail "merged dependencies miss a changed depfile"
touch "$other"
build_obj unrelated
[ "$(stamp)" = "$before" ]||fail "object rebuilt for a header it does not name"
touch "$probe"
build_obj changed
[ "$(stamp)" != "$before" ]||fail "a changed header did not rebuild its object"
build_obj settled
! grep -Fq "$probe" "$O2/.deps.mk"||fail "merged dependencies keep a dropped header"
printf '%s: %s\n%s:\n' "$obj" "$probe" "$probe" >>"${obj%.o}.d"
before=$(stamp)
rm -f "$probe"
build_obj deleted
[ "$(stamp)" != "$before" ]||fail "a deleted header did not rebuild its object"
rm -f "$other"
[ "$(stat -c %Y "$O2/libs/builtin.a")" = "$amtime1" ]||
	fail "libs archive was rebuilt for a kernel header"
check_unchanged "header change and deletion"

before=$(stamp)
(cd "$WORK/cwd"&&make -C "$TOPDIR" O="$O2" ARCH="$ARCH" "$obj") >"$WORK/depend-cwd.log" 2>&1 ||
	{ tail -30 "$WORK/depend-cwd.log"; fail "build from another directory failed"; }
[ "$(stamp)" = "$before" ]||fail "object rebuilt from another working directory"
# set both options each time, their defaults differ by architecture
build_with(){
	make -C "$TOPDIR" O="$O2" ARCH="$ARCH" LTO="$1" OPTIMIZE="$2" "$obj" >"$WORK/depend-option.log" 2>&1 ||
		{ tail -30 "$WORK/depend-option.log"; fail "build with LTO=$1 OPTIMIZE=$2 failed"; }
}
build_with 0 2
for options in '1 2' '0 2' '0 1' '0 2';do
	before=$(stamp)
	build_with $options
	[ "$(stamp)" != "$before" ]||fail "object not rebuilt after LTO and OPTIMIZE became $options"
done
check_unchanged "working directory and option changes"

o3_object_mtime=$(stat -c %Y "$O3/${KERNEL_FIRST}.o")
o3_archive_mtime=$(stat -c %Y "$O3/libs/builtin.a")
make -C "$TOPDIR" O="$O2" ARCH="$ARCH" clean >"$WORK/clean.log" 2>&1 ||
	{ tail -30 "$WORK/clean.log"; fail "clean failed"; }
[ ! -e "$O2/libs/builtin.a" ]||fail "clean left O2 libs archive"
[ ! -e "$O2/${KERNEL_FIRST}.o" ]||fail "clean left O2 kernel object"
[ ! -e "$O2/.deps.mk" ]||fail "clean left O2 merged dependencies"
[ -f "$O3/libs/builtin.a" ]&&[ -f "$O3/${KERNEL_FIRST}.o" ]||
	fail "clean of one O removed another O's outputs"
[ "$(stat -c %Y "$O3/${KERNEL_FIRST}.o")" = "$o3_object_mtime" ]||
	fail "clean of one O changed another O's kernel object"
[ "$(stat -c %Y "$O3/libs/builtin.a")" = "$o3_archive_mtime" ]||
	fail "clean of one O changed another O's libs archive"
make -C "$TOPDIR" O="$O2" ARCH="$ARCH" -j"$JOBS" \
	"$O2/libs/builtin.a" "$O2/${KERNEL_FIRST}.o" >"$WORK/rebuild.log" 2>&1 ||
	{ tail -30 "$WORK/rebuild.log"; fail "rebuild after clean failed"; }
[ -f "$O2/libs/builtin.a" ]&&[ -f "$O2/${KERNEL_FIRST}.o" ]||
	fail "rebuilt O is missing outputs"
[ "$(stat -c %Y "$O3/${KERNEL_FIRST}.o")" = "$o3_object_mtime" ]||
	fail "rebuild of one O changed another O's kernel object"
[ "$(stat -c %Y "$O3/libs/builtin.a")" = "$o3_archive_mtime" ]||
	fail "rebuild of one O changed another O's libs archive"
check_unchanged "clean and rebuild of one O"

if [ "$FULL" = 1 ];then
	(
		cd "$WORK/cwd"
		make -C "$TOPDIR" O="$O" ARCH="$ARCH" -j"$JOBS" all
	) >"$WORK/all.log" 2>&1 ||
		{ show_build_errors "$WORK/all.log"; fail "full build failed"; }
	check_unchanged "full build"
	if ! python3 - "$O/compile_commands.json" "$TOPDIR" "$O" "$KERNEL_FIRST" <<'PY'
import json
import sys

path, topdir, outdir, source = sys.argv[1:5]
with open(path, encoding='utf-8') as stream:
    entries = json.load(stream)
matches = [entry for entry in entries if entry['file'] == source]
if len(matches) != 1:
    raise SystemExit(f'expected one entry for {source}, got {len(matches)}')
entry = matches[0]
if entry['directory'] != topdir:
    raise SystemExit(f'wrong directory: {entry["directory"]} != {topdir}')
if not entry['output'].startswith(outdir.rstrip('/') + '/'):
    raise SystemExit(f'output outside O: {entry["output"]}')
PY
	then
		fail "compile database does not describe the source tree"
	fi
fi

echo "out-of-tree selftest: PASS"
