#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Build the device-tree ACPI description library for the host and run it:
#   utils/acpi-dt-dump.sh <dtb> <output directory>
# The tables match what the kernel's provider adds, minus the services
# (SMEM, SPMI arbiter, shared page) only a running system can answer.
set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
[ $# -eq 2 ] || { echo "usage: $0 <dtb> <output directory>" >&2; exit 2; }
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/include" "$2"
echo '/* host build */' > "$WORK/include/defines.h"
DT="$TOPDIR/kernel/drivers/base/acpi/dt"
FDT="$TOPDIR/libs/libfdt/upstream/libfdt"
FDTINC="$TOPDIR/libs/libfdt"
mapfile -t DRIVERS < <(make -s -f "$TOPDIR/kernel/drivers/acpi.mk" ACPI_DT_HOST=1 acpi-sources)
for i in "${!DRIVERS[@]}";do DRIVERS[$i]="$TOPDIR/${DRIVERS[$i]}";done
${CC:-cc} -O1 -Wall -Wextra -Wno-unused-parameter -DACPI_DT_HOST \
	-I"$WORK/include" -I"$TOPDIR/include" -I"$FDTINC" -I"$FDT" -I"$DT" \
	-include "$FDTINC/libfdt_env.h" -o "$WORK/acpi-dt-dump" \
	"$TOPDIR/utils/acpi-dt-dump.c" $(find "$DT" -maxdepth 1 -name '*.c' ! -name provider.c | sort) "${DRIVERS[@]}" \
	"$TOPDIR/kernel/firmware/acpi/aml/bytes.c" "$FDT/fdt.c" "$FDT/fdt_ro.c" "$FDT/fdt_strerror.c" \
	"$FDT/fdt_addresses.c" "$FDT/fdt_rw.c" "$FDT/fdt_wip.c"
"$WORK/acpi-dt-dump" "$1" "$2"
