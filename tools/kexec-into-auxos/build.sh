#!/bin/bash
# Build kexec-into-auxos.ko, its loaders and the standalone kallsyms insmod.
#   KDIR=<android15-6.6 source> KOUT=<its out dir with the device's .config
#   and modules_prepare done> KRELEASE=<the device's uname -r> build.sh OUTDIR
# or, for one module every kernel of the KMI loads (build-gki.sh does this):
#   KDIR=<a GKI tree with modules_prepare done, as the DDK has> build.sh OUTDIR
# Use tests/host-test.sh to build and test the host loader.
# See docs/design/kexec-into-auxos.md for where the GKI source comes from.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../.." && pwd)
out=${1:?output dir}
: "${KDIR:?KDIR: the android15-6.6 source or a prepared GKI tree}"
# Without KOUT the tree is KDIR itself; without KRELEASE the tree's release
# stays in vermagic, which modversions kernels do not compare.
args=()
if [ -n "${KOUT:-}" ]; then
	args+=(O="$KOUT")
fi
if [ -n "${KRELEASE:-}" ]; then
	args+=(KERNELRELEASE="$KRELEASE")
fi
resolve_version() {
	local line date sha ver=""
	if line=$(git -C "$here" log -1 --date=format:%Y.%m.%d --format='%cd %H' 2>/dev/null); then
		read -r date sha _ <<< "$line"
		if [ -n "$date" ] && [ "${#sha}" -ge 12 ]; then
			ver="${date}.r${sha:0:12}"
		fi
	fi
	if [ -z "$ver" ]; then
		ver=${KEXEC_INTO_AUXOS_VERSION:-${AKL_VERSION:-0.1.0-dev}}
	fi
	case "$ver" in
	""|*[!A-Za-z0-9._+-]*)
		echo "build.sh: invalid module version '$ver'" >&2
		return 1
		;;
	esac
	printf '%s\n' "$ver"
}

mod_version=$(resolve_version)
mkdir -p "$out/mod"
for part in core stage place netlink jump scan bitmap shared late debug; do
	cp "$here/kexec-into-auxos-$part.c" "$out/mod/"
done
cp "$here/kexec-into-auxos.h" "$here/kexec-into-auxos-internal.h" \
	"$here/kexec-into-auxos-classify.h" "$here/kexec-into-auxos-version.h" \
	"$here/kexec-into-auxos-tramp.S" "$here/Kbuild" "$out/mod/"
make -C "$KDIR" "${args[@]}" ARCH=arm64 LLVM=1 \
	KBUILD_MODPOST_WARN=1 KEXEC_INTO_AUXOS_VERSION="$mod_version" M="$out/mod" modules
"$here/build-gki.sh" --check "$out/mod/kexec-into-auxos.ko" "${KMI:-android15-6.6}" "$mod_version"
cp "$out/mod/kexec-into-auxos.ko" "$out/"
fdt=$top/libs/libfdt/upstream/libfdt
srcs=("$here/kexec-into-auxos-load.c" "$here/kexec-into-auxos-load-regions.c" \
	"$here/kexec-into-auxos-load-tree.c" "$here/kexec-into-auxos-load-payload.c" \
	"$here/kexec-into-auxos-genl.c" "$fdt"/fdt.c "$fdt"/fdt_ro.c "$fdt"/fdt_rw.c "$fdt"/fdt_wip.c \
	"$fdt"/fdt_strerror.c "$fdt"/fdt_addresses.c "$fdt"/fdt_check.c)
# no RTC reference from a clock before this build's year
floor=-DAUXKEXEC_TIME_FLOOR=$(date -u -d "$(date -u +%Y)-01-01" +%s)LL
aarch64-linux-gnu-gcc -O2 -static -Wall "$floor" -I"$fdt" -I"$here" -o "$out/kexec-into-auxos-load" "${srcs[@]}"
cc -O2 -Wall "$floor" -I"$fdt" -I"$here" -o "$out/kexec-into-auxos-load-host" "${srcs[@]}"
aarch64-linux-gnu-gcc -O2 -static -Wall -o "$out/ksym-insmod" "$here/ksym-insmod.c"
# the netlink family check, run on a device with the module loaded
aarch64-linux-gnu-gcc -O2 -static -Wall -I"$here" -o "$out/kexec-into-auxos-genl-test" \
	"$here/tests/genl-test.c" "$here/kexec-into-auxos-genl.c"
ls -l "$out/kexec-into-auxos.ko" "$out/kexec-into-auxos-load" "$out/ksym-insmod" \
	"$out/kexec-into-auxos-genl-test"
# the kexec test payload: waits, then PSCI SYSTEM_RESET
clang --target=aarch64-linux-gnu -c "$here/hello-payload.S" -o "$out/hello.o"
ld.lld --image-base=0 -Ttext=0 --oformat=binary -e _start "$out/hello.o" -o "$out/hello.Image"
printf 'x' > "$out/empty.cpio"
ls -l "$out/hello.Image"
