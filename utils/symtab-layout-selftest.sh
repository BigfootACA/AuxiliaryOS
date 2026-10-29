#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu

top=${1:-$(pwd)}
output=$2
gen_symtab=${3:-$output/gen-symtab}
mkdir -p "$output"
cc=${HOSTCC:-cc}
objcopy=${OBJCOPY:-objcopy}
objdump=${OBJDUMP:-objdump}
nm=${NM:-nm}

cat > "$output/symtab-input.c" <<'EOF'
void first_symbol(void) { }
void second_symbol_with_a_long_enough_name_to_grow_the_table(void) { }
int data_symbol = 42;
EOF
awk 'BEGIN{for(i=0;i<120000;i++)printf "int generated_symbol_%d = %d;\n",i,i}' \
	>> "$output/symtab-input.c"
cat > "$output/symtab-input.ld" <<'EOF'
SECTIONS {
	. = 0x1000;
	.text : { text_start = .; *(.text .text.*) }
	.setup.stack : { *(.setup.stack) }
	.setup.heap : { *(.setup.heap) }
	.symbols : ALIGN(0x1000) { symbols_start = .; *(.symbols) }
	/DISCARD/ : { *(.comment .note .note.*) }
}
EOF
cat > "$output/symtab-boundaries.S" <<'EOF'
.globl kernel_start, setuphead_start, setupdata_start, setupcode_start
.globl initdata_start, mmudata_start, rodata_start, data_start, bss_start
.globl got_start, reldyn_start, reladyn_start, setupstack_start
.globl setupheap_start
kernel_start:
setuphead_start:
setupdata_start:
setupcode_start:
initdata_start:
mmudata_start:
rodata_start:
data_start:
bss_start:
got_start:
reldyn_start:
reladyn_start:
.section .setup.stack,"aw"
setupstack_start:
.space 4096
.section .setup.heap,"aw"
setupheap_start:
.space 4096
EOF
$cc -c "$output/symtab-boundaries.S" -o "$output/symtab-boundaries.o"
cat > "$output/symtab-placeholder.S" <<'EOF'
.section .symbols,"a"
.globl symbols
symbols:
.byte 0
.byte 0
.size symbols, 2
EOF
$cc -c "$output/symtab-placeholder.S" -o "$output/symtab-placeholder.o"
$cc -fno-lto -ffreestanding -fno-stack-protector -c \
	"$output/symtab-input.c" -o "$output/symtab-input.o"
$cc -Wl,--script="$output/symtab-input.ld" -o "$output/thin.elf" \
	"$output/symtab-input.o" "$output/symtab-boundaries.o" \
	"$output/symtab-placeholder.o" -nostdlib
"$gen_symtab" "$output/thin.elf" "$output/table.bin"
cat > "$output/symtab-table.S" <<'EOF'
.section .symbols,"a"
.globl symbols
symbols:
.incbin "TABLE"
.size symbols, .-symbols
EOF
sed "s|TABLE|$output/table.bin|" "$output/symtab-table.S" > "$output/symtab-table-path.S"
$cc -c "$output/symtab-table-path.S" -o "$output/table.o"
$cc -Wl,--script="$output/symtab-input.ld" -o "$output/final.elf" \
	"$output/symtab-input.o" "$output/symtab-boundaries.o" \
	"$output/table.o" -nostdlib
NM="$nm" OBJDUMP="$objdump" \
	"$top/utils/check-symtab-layout.sh" \
	"$output/thin.elf" "$output/final.elf" "$output/table.bin"

: > "$output/empty.bin"
for section in .setup.stack .setup.heap;do
	for kind in missing empty;do
		case "$kind" in
			missing)$objcopy --remove-section="$section" \
				"$output/final.elf" "$output/$kind.elf";;
			empty)$objcopy --update-section="$section=$output/empty.bin" \
				"$output/final.elf" "$output/$kind.elf";;
		esac
		if NM="$nm" OBJDUMP="$objdump" \
			"$top/utils/check-symtab-layout.sh" "$output/thin.elf" \
			"$output/$kind.elf" "$output/table.bin" >"$output/$kind.log" 2>&1;then
			echo "layout check accepted $kind $section" >&2
			exit 1
		fi
		grep -Fq "$section $kind" "$output/$kind.log"||{
			cat "$output/$kind.log" >&2
			exit 1
		}
	done
done

table_size=$(wc -c < "$output/table.bin")
if [ "$table_size" -le 2097152 ];then
	echo "symtab generator did not produce its expected large table" >&2
	exit 1
fi
echo "symtab layout selftest passed"
