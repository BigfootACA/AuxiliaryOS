#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
# Build the device-tree ACPI description library for the host and run it:
#   utils/acpi-dt-dump.sh <dtb> <output directory>
# The tables match what the kernel's provider adds, minus the services
# (SMEM, SPMI arbiter, shared page) only a running system can answer.
set -euo pipefail
TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
[ $# -eq 2 ] || { echo "usage: $0 <dtb> <output directory>" >&2; exit 2; }
camera_flags=()
# Match the target's default. Enable the camera PEP only on explicit request.
case "${ACPI_DT_CAMSS_PEP:-0}" in
	0) ;;
	1) camera_flags+=(-DCONFIG_VIDEO_QCOM_CAMSS_PEP=1) ;;
	*) echo 'ACPI_DT_CAMSS_PEP must be 0 or 1' >&2; exit 2 ;;
esac
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$2"
DT="$TOPDIR/kernel/drivers/base/acpi/dt"
FDT="$TOPDIR/libs/libfdt/upstream/libfdt"
mapfile -t DRIVERS < <(make -s -f "$TOPDIR/kernel/drivers/acpi.mk" ACPI_DT_HOST=1 acpi-sources)
for i in "${!DRIVERS[@]}";do DRIVERS[$i]="$TOPDIR/${DRIVERS[$i]}";done
: > "$WORK/panel.bin"
for dts in "$TOPDIR"/data/panel/*.dts;do
	[ -e "$dts" ] || continue
	cpp -x assembler-with-cpp -I"$TOPDIR/include" "$dts" -o "$WORK/panel.dts"
	dtc -q -I dts -O dtb -o "$WORK/panel.dtb" "$WORK/panel.dts"
	cat "$WORK/panel.dtb" >> "$WORK/panel.bin"
	n=$(stat -c %s "$WORK/panel.dtb")
	dd if=/dev/zero bs=1 count=$(((8-n%8)%8)) status=none >> "$WORK/panel.bin"
done
{
	echo '#include<stdint.h>'
	echo 'const uint8_t panel_embedded_data[] __attribute__((aligned(8)))={'
	od -An -v -tu1 "$WORK/panel.bin" | awk '{for(i=1;i<=NF;i++)printf "%s,",$i}'
	echo '0};'
	echo "const uint64_t panel_embedded_size=$(stat -c %s "$WORK/panel.bin");"
} > "$WORK/panel-embedded.c"
cat > "$WORK/dyndbg-stub.c" <<'EOF'
#include<kernel/core/dyndbg.h>
bool dyndbg_site_enabled(dyndbg_site*site){
	(void)site;
	return false;
}
void dyndbg_log_printf(dyndbg_site*site,const char*format,...){
	(void)site;
	(void)format;
}
EOF
${CC:-cc} -O1 -ffunction-sections -fdata-sections -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-unused-variable -fshort-wchar -DACPI_DT_HOST "${camera_flags[@]}" \
	-include "$TOPDIR/utils/of-host.h" -I"$TOPDIR/include" -idirafter "$TOPDIR/include/stdc" -I"$FDT" -I"$DT" -o "$WORK/acpi-dt-dump" \
	"$TOPDIR/utils/acpi-dt-dump.c" "$TOPDIR/utils/test-of-host.c" "$WORK/panel-embedded.c" "$WORK/dyndbg-stub.c" $(find "$DT" -maxdepth 1 -name '*.c' ! -name provider.c | sort) "${DRIVERS[@]}" \
	"$TOPDIR/kernel/firmware/acpi/aml/bytes.c" "$TOPDIR/kernel/firmware/acpi/supply-ready.c" \
	"$FDT/fdt.c" "$FDT/fdt_ro.c" "$FDT/fdt_strerror.c" \
	"$FDT/fdt_addresses.c" "$FDT/fdt_rw.c" "$FDT/fdt_wip.c" -Wl,--gc-sections
"$WORK/acpi-dt-dump" "$1" "$2"
