#!/bin/bash
# Build kexec-into-auxos.ko and a static aarch64 kexec-into-auxos-load.
#   KDIR=<android15-6.6 source> KOUT=<its out dir with the device's .config
#   and modules_prepare done> KRELEASE=<the device's uname -r> build.sh OUTDIR
# Also builds kexec-into-auxos-load-host for checking plans on the host.
# See docs/design/kexec-into-auxos.md for where the GKI source comes from.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../.." && pwd)
out=${1:?output dir}
: "${KDIR:?KDIR: the android15-6.6 source}" "${KOUT:?KOUT: its prepared out dir}" "${KRELEASE:?KRELEASE: the device uname -r}"
mkdir -p "$out/mod"
cp "$here/kexec-into-auxos-core.c" "$here/kexec-into-auxos.h" "$here/kexec-into-auxos-classify.h" "$here/kexec-into-auxos-tramp.S" "$here/Kbuild" "$out/mod/"
make -C "$KDIR" O="$KOUT" ARCH=arm64 LLVM=1 KERNELRELEASE="$KRELEASE" \
	KBUILD_MODPOST_WARN=1 M="$out/mod" modules
cp "$out/mod/kexec-into-auxos.ko" "$out/"
fdt=$top/libs/libfdt/upstream/libfdt
srcs=("$here/kexec-into-auxos-load.c" "$fdt"/fdt.c "$fdt"/fdt_ro.c "$fdt"/fdt_rw.c "$fdt"/fdt_wip.c \
	"$fdt"/fdt_strerror.c "$fdt"/fdt_addresses.c)
# no RTC reference from a clock before this build's year
floor=-DAUXKEXEC_TIME_FLOOR=$(date -u -d "$(date -u +%Y)-01-01" +%s)LL
aarch64-linux-gnu-gcc -O2 -static -Wall "$floor" -I"$fdt" -I"$here" -o "$out/kexec-into-auxos-load" "${srcs[@]}"
cc -O2 -Wall "$floor" -I"$fdt" -I"$here" -o "$out/kexec-into-auxos-load-host" "${srcs[@]}"
ls -l "$out/kexec-into-auxos.ko" "$out/kexec-into-auxos-load" "$out/kexec-into-auxos-load-host"
# the kexec test payload: waits, then PSCI SYSTEM_RESET
clang --target=aarch64-linux-gnu -c "$here/hello-payload.S" -o "$out/hello.o"
ld.lld --image-base=0 -Ttext=0 --oformat=binary -e _start "$out/hello.o" -o "$out/hello.Image"
printf 'x' > "$out/empty.cpio"
ls -l "$out/hello.Image"
