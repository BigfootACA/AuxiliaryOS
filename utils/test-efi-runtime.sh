#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu
top=$(cd "$(dirname "$0")/.." && pwd)
out=$1
mkdir -p "$out/runtime-stubs/arch/arm64" "$out/runtime-stubs/reference"
for header in arch/arm64/mmu.h platform.h reference/current_el.h reference/tcr.h reference/ttbr.h reference/sctlr.h;do
	touch "$out/runtime-stubs/$header"
done
# Compile the production RTC callers without the unrelated device driver.
awk '/^static int pm8xxx_read_nvmem_offset/{exit} /^static int pm8xxx_read_uefi_offset/{copy=1} copy' \
	"$top/kernel/drivers/rtc/pm8xxx.c" >"$out/rtc-functions.inc"
cc -Wall -Wextra -Werror -fshort-wchar -I"$out/runtime-stubs" -I"$out" -I"$top/include" \
	"$top/utils/test-efi-runtime.c" -pthread -o "$out/test-efi-runtime"
"$out/test-efi-runtime"
