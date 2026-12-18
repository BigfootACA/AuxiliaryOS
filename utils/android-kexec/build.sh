#!/bin/bash
# Build auxkexec-mod.ko and a static aarch64 auxkexec-load.
#   KDIR=<android15-6.6 source> KOUT=<its out dir with the device's .config
#   and modules_prepare done> KRELEASE=<the device's uname -r> build.sh OUTDIR
# Also builds auxkexec-load-host for checking plans on the host.
# See docs/design/android-kexec.md for where the GKI source comes from.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../.." && pwd)
out=${1:?output dir}
: "${KDIR:?KDIR: the android15-6.6 source}" "${KOUT:?KOUT: its prepared out dir}" "${KRELEASE:?KRELEASE: the device uname -r}"
mkdir -p "$out/mod"
cp "$here/auxkexec.c" "$here/auxkexec.h" "$here/auxkexec-classify.h" "$here/auxkexec-tramp.S" "$here/Kbuild" "$out/mod/"
make -C "$KDIR" O="$KOUT" ARCH=arm64 LLVM=1 KERNELRELEASE="$KRELEASE" \
	KBUILD_MODPOST_WARN=1 M="$out/mod" modules
cp "$out/mod/auxkexec-mod.ko" "$out/"
fdt=$top/libs/libfdt/upstream/libfdt
srcs=("$here/auxkexec-load.c" "$fdt"/fdt.c "$fdt"/fdt_ro.c "$fdt"/fdt_rw.c "$fdt"/fdt_wip.c \
	"$fdt"/fdt_strerror.c "$fdt"/fdt_addresses.c)
# no RTC reference from a clock before this build's year
floor=-DAUXKEXEC_TIME_FLOOR=$(date -u -d "$(date -u +%Y)-01-01" +%s)LL
aarch64-linux-gnu-gcc -O2 -static -Wall "$floor" -I"$fdt" -I"$here" -o "$out/auxkexec-load" "${srcs[@]}"
cc -O2 -Wall "$floor" -I"$fdt" -I"$here" -o "$out/auxkexec-load-host" "${srcs[@]}"
ls -l "$out/auxkexec-mod.ko" "$out/auxkexec-load" "$out/auxkexec-load-host"
# the kexec test payload: waits, then PSCI SYSTEM_RESET
clang --target=aarch64-linux-gnu -c "$here/hello-payload.S" -o "$out/hello.o"
ld.lld --image-base=0 -Ttext=0 --oformat=binary -e _start "$out/hello.o" -o "$out/hello.Image"
printf 'x' > "$out/empty.cpio"
ls -l "$out/hello.Image"
