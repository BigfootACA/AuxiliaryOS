#!/bin/bash
# Build one kexec-into-auxos.ko that every kernel of a GKI KMI loads, in the
# DDK container for that KMI (https://github.com/Ylarod/ddk, ddk-min: the GKI
# tree with modules_prepare done and its clang).
#   build-gki.sh OUTDIR [KMI]            build (KMI defaults to android15-6.6)
#   build-gki.sh --check MODULE [KMI] [VERSION]  only check a built module
# DDK_IMAGE names another image; the default is pinned by digest per KMI.
# podman is used when present, else docker. The loader is userspace and
# kernel-independent; build.sh builds it as before.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)

# Per KMI: the DDK image digest and the size of struct module in that KMI.
kmi_image() {
	case "$1" in
	android15-6.6) echo "ghcr.io/ylarod/ddk-min@sha256:51159bc935c75a282fc65bc87e02f16bd098d1cdf55dc558c4fdd0fcf7a132e2" ;;
	*) return 1 ;;
	esac
}
kmi_module_size() {
	case "$1" in
	android15-6.6) echo 0x600 ;;
	*) return 1 ;;
	esac
}

# check MODULE KMI: the module's struct module is the KMI's, it has a
# __versions section (so a modversions kernel leaves the release out of the
# vermagic compare), its vermagic is that of the KMI's kernel line, and
# .modinfo carries version + srcversion for the launcher's manifest/reload check.
check() {
	local module=$1 kmi=$2 expected=${3:-} want size magic version modver srcver
	want=$(kmi_module_size "$kmi") || {
		echo "build-gki.sh: no struct module size known for KMI $kmi" >&2
		return 1
	}
	size=$(readelf -S -W "$module" |
		sed -n 's/.* \.gnu\.linkonce\.this_module  *PROGBITS  *[0-9a-f]*  *[0-9a-f]*  *\([0-9a-f]*\) .*/0x\1/p')
	if [ -z "$size" ] || [ $((size)) -ne $((want)) ]; then
		echo "build-gki.sh: struct module is ${size:-missing}, KMI $kmi has $want" >&2
		return 1
	fi
	if ! readelf -S -W "$module" | grep -q ' __versions '; then
		echo "build-gki.sh: the module has no __versions section" >&2
		return 1
	fi
	magic=$(strings -a "$module" | sed -n 's/^vermagic=//p' | head -n 1)
	version=${kmi#android*-}
	case "$magic" in
	"$version".*" SMP preempt mod_unload modversions aarch64") ;;
	*)
		echo "build-gki.sh: vermagic '$magic' is not a $kmi modversions kernel's" >&2
		return 1
		;;
	esac
	modver=$(readelf -p .modinfo "$module" 2>/dev/null |
		sed -n 's/^ *\[[^]]*\] *version=//p' | head -n 1)
	if [ -z "$modver" ]; then
		echo "build-gki.sh: the module has no version metadata" >&2
		return 1
	fi
	if [ -n "$expected" ] && [ "$modver" != "$expected" ]; then
		echo "build-gki.sh: module version '$modver' does not match '$expected'" >&2
		return 1
	fi
	srcver=$(readelf -p .modinfo "$module" 2>/dev/null |
		sed -n 's/^ *\[[^]]*\] *srcversion=//p' | head -n 1)
	case "$srcver" in
	""|*[!0-9A-Fa-f]*)
		echo "build-gki.sh: the module has no valid srcversion metadata" >&2
		return 1
		;;
	esac
}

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
		echo "build-gki.sh: invalid module version '$ver'" >&2
		return 1
		;;
	esac
	printf '%s\n' "$ver"
}

if [ "${1:-}" = --check ]; then
	check "${2:?module}" "${3:-android15-6.6}" "${4:-}"
	exit
fi

out=${1:?output dir}
kmi=${2:-android15-6.6}
image=${DDK_IMAGE:-$(kmi_image "$kmi")} || {
	echo "build-gki.sh: no DDK image known for KMI $kmi; set DDK_IMAGE" >&2
	exit 1
}
runtime=$(command -v podman || command -v docker) || {
	echo "build-gki.sh: neither podman nor docker" >&2
	exit 1
}
mod_version=$(resolve_version)
mkdir -p "$out/mod"
for part in core stage place netlink jump scan bitmap shared late debug; do
	cp "$here/kexec-into-auxos-$part.c" "$out/mod/"
done
cp "$here/kexec-into-auxos.h" "$here/kexec-into-auxos-internal.h" \
	"$here/kexec-into-auxos-tramp.S" "$here/kexec-into-auxos-classify.h" \
	"$here/kexec-into-auxos-version.h" "$here/Kbuild" "$out/mod/"
# The tree inside must be the KMI's: the image names KDIR after it.
"$runtime" run --rm --platform linux/amd64 -e KMI="$kmi" -e KEXEC_INTO_AUXOS_VERSION="$mod_version" \
	-v "$(cd "$out/mod" && pwd)":/work:Z "$image" \
	sh -c '[ "$(basename "$KDIR")" = "$KMI" ] || { echo "the image tree is $KDIR, not $KMI" >&2; exit 1; }
		make -C "$KDIR" KBUILD_MODPOST_WARN=1 KEXEC_INTO_AUXOS_VERSION="$KEXEC_INTO_AUXOS_VERSION" M=/work modules >&2'
check "$out/mod/kexec-into-auxos.ko" "$kmi" "$mod_version"
cp "$out/mod/kexec-into-auxos.ko" "$out/"
ls -l "$out/kexec-into-auxos.ko"
