#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Build the unmodified systemd-boot ARM64 EFI application.
#
# SYSTEMD_SRC must be a complete systemd checkout at the pinned commit below:
#   git clone https://github.com/systemd/systemd.git
#   git -C systemd checkout --detach \
#       8f6236164cb6d06982b7c6649df6417c4e3fe526
#
# The build rejects another revision or local changes under src/boot,
# src/fundamental and tools/elf2efi.py.  It also verifies the resulting EFI
# image against utils/systemd-boot.sha256.  Update that file only after
# reviewing a deliberate source or toolchain change.

set -euo pipefail

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
SYSTEMD_SRC="${SYSTEMD_SRC:-}"
SYSTEMD_COMMIT=8f6236164cb6d06982b7c6649df6417c4e3fe526
EXPECTED_SHA256_FILE="$TOPDIR/utils/systemd-boot.sha256"
CC="${CC:-aarch64-linux-gnu-gcc}"
OUTPUT="$BUILD_DIR/systemd-boot-build"

if [ -z "$SYSTEMD_SRC" ]||[ ! -f "$SYSTEMD_SRC/src/boot/boot.c" ]||
	[ ! -f "$SYSTEMD_SRC/src/fundamental/bootspec-fundamental.c" ];then
	echo 'SYSTEMD_SRC must name a complete systemd source tree' >&2
	exit 2
fi
commit="$(git -C "$SYSTEMD_SRC" rev-parse HEAD 2>/dev/null)"||{
	echo 'SYSTEMD_SRC must be a git checkout' >&2
	exit 2
}
if [ "$commit" != "$SYSTEMD_COMMIT" ];then
	echo "SYSTEMD_SRC is $commit, expected $SYSTEMD_COMMIT" >&2
	exit 2
fi
if [ -n "$(git -C "$SYSTEMD_SRC" status --porcelain --untracked-files=all -- \
	src/boot src/fundamental tools/elf2efi.py)" ];then
	echo 'SYSTEMD_SRC has local changes in the systemd-boot inputs' >&2
	exit 2
fi
SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-$(git -C "$SYSTEMD_SRC" show -s --format=%ct HEAD)}"
export SOURCE_DATE_EPOCH
for tool in "$CC" python3 sha256sum git;do
	command -v "$tool" >/dev/null
done

version_tag="$(tr -d '\r\n' <"$SYSTEMD_SRC/meson.version")"
case "$version_tag" in
	''|*[!0-9A-Za-z.~-]*)
		echo "invalid systemd version: $version_tag" >&2
		exit 2
		;;
esac
version_major="${version_tag%%[!0-9]*}"
version_minor=0
version_tail="${version_tag#*.}"
if [ "$version_tail" != "$version_tag" ];then
	version_minor="${version_tail%%[!0-9]*}"
	version_minor="${version_minor:-0}"
fi
if [ -z "$version_major" ];then
	echo "invalid systemd version: $version_tag" >&2
	exit 2
fi

mkdir -p "$OUTPUT/obj" "$OUTPUT/gen"
{
	printf '%s\n' '#define ENABLE_TPM 0'
	printf '%s\n' '#define HAVE_WARNING_ZERO_LENGTH_BOUNDS 0'
	printf '%s\n' '#define HAVE_WARNING_ZERO_AS_NULL_POINTER_CONSTANT 0'
	printf '%s\n' '#define COLOR_NORMAL EFI_TEXT_ATTR(EFI_LIGHTGRAY, EFI_BLACK)'
	printf '%s\n' '#define COLOR_ENTRY EFI_TEXT_ATTR(EFI_LIGHTGRAY, EFI_BLACK)'
	printf '%s\n' '#define COLOR_HIGHLIGHT EFI_TEXT_ATTR(EFI_BLACK, EFI_LIGHTGRAY)'
	printf '%s\n' '#define COLOR_EDIT EFI_TEXT_ATTR(EFI_BLACK, EFI_LIGHTGRAY)'
	printf '#define PROJECT_VERSION "%s"\n' "$version_major"
	printf '#define VERSION_TAG "%s"\n' "$version_tag"
	printf '%s\n' '#define PROJECT_URL "https://systemd.io/"'
	printf '%s\n' '#define RELATIVE_SOURCE_PATH "src"'
} >"$OUTPUT/gen/efi-config.h"
printf '%s\n' '/* generated */' '#define GIT_VERSION VERSION_TAG' >"$OUTPUT/gen/version.h"

cflags=(
	-DSD_BOOT=1 -DEFI_MACHINE_TYPE_NAME='"aa64"'
	-ffreestanding -fno-strict-aliasing -fshort-wchar
	-fwide-exec-charset=UCS2 -mstack-protector-guard=global
	-mgeneral-regs-only -fcf-protection=none -fno-stack-protector
	-fvisibility=hidden -fno-asynchronous-unwind-tables -fno-exceptions
	-fno-unwind-tables -I"$SYSTEMD_SRC/src/fundamental"
	-I"$SYSTEMD_SRC/src/boot" -I"$SYSTEMD_SRC/src" -I"$OUTPUT/gen"
	-ffile-prefix-map="$SYSTEMD_SRC"=/src/systemd
	-ffile-prefix-map="$OUTPUT"=/build/systemd-boot
	-O2 -g -fPIE -include "$OUTPUT/gen/efi-config.h"
)
sources=(
	bootspec-fundamental.c chid-fundamental.c edid-fundamental.c
	efivars-fundamental.c sha1-fundamental.c sha256-fundamental.c
	string-util-fundamental.c uki.c
)
objects=()
for source in "${sources[@]}";do
	object="$OUTPUT/obj/${source%.c}.o"
	"$CC" "${cflags[@]}" -c "$SYSTEMD_SRC/src/fundamental/$source" -o "$object"
	objects+=("$object")
done
sources=(
	bcd.c boot.c chid.c console.c device-path-util.c devicetree.c
	drivers.c edid.c efi-efivars.c efi-firmware.c efi-log.c efi-string.c
	export-vars.c graphics.c initrd.c line-edit.c measure.c
	part-discovery.c pe.c random-seed.c secure-boot.c shim.c smbios.c
	sysfail.c ticks.c url-discovery.c util.c vmm.c
)
for source in "${sources[@]}";do
	object="$OUTPUT/obj/${source%.c}.o"
	"$CC" "${cflags[@]}" -c "$SYSTEMD_SRC/src/boot/$source" -o "$object"
	objects+=("$object")
done

"$CC" -nostdlib -static-pie -Wl,--entry=efi_main -Wl,--fatal-warnings \
	-Wl,-static,-pie,--no-dynamic-linker,-z,text \
	-Wl,-z,nopack-relative-relocs \
	-z common-page-size=4096 -z max-page-size=4096 \
	-z noexecstack -z relro -z separate-code \
	-fcf-protection=none -fno-asynchronous-unwind-tables \
	-fno-exceptions -fno-unwind-tables "${objects[@]}" -lgcc \
	-o "$OUTPUT/systemd-bootaa64.elf"
python3 "$SYSTEMD_SRC/tools/elf2efi.py" \
	--version-major="$version_major" --version-minor="$version_minor" \
	--efi-major=1 --efi-minor=1 --subsystem=10 --minimum-sections=0 \
	--copy-sections=.sbat,.sdmagic,.osrel \
	"$OUTPUT/systemd-bootaa64.elf" "$OUTPUT/systemd-bootaa64.efi"

expected_sha256="$(awk 'NR == 1 { print $1 }' "$EXPECTED_SHA256_FILE")"
actual_sha256="$(sha256sum "$OUTPUT/systemd-bootaa64.efi" | awk '{ print $1 }')"
if [ "$actual_sha256" != "$expected_sha256" ];then
	echo "systemd-boot SHA-256 mismatch: expected $expected_sha256" >&2
	echo "got $actual_sha256; update utils/systemd-boot.sha256 only after review" >&2
	exit 1
fi

printf 'systemd-boot EFI image: %s\n' "$OUTPUT/systemd-bootaa64.efi"
