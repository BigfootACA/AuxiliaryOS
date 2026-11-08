#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu

top=${1:-$(pwd)}
output=$2
gen_symtab=${3:-$output/gen-symtab}
old_checker=${4:-"$top/utils/check-symtab-layout.sh"}
old_checker=${OLD_CHECKER:-$old_checker}
mkdir -p "$output"
cc=${HOSTCC:-cc}
objcopy=${OBJCOPY:-objcopy}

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
python3 "$top/utils/check-symtab-layout.py" \
	"$output/thin.elf" "$output/final.elf" "$output/table.bin"
if [ -x "$old_checker" ];then
	"$old_checker" "$output/thin.elf" "$output/final.elf" \
		"$output/table.bin"
fi

: > "$output/empty.bin"
for section in .setup.stack .setup.heap;do
	for kind in missing empty;do
		case "$kind" in
			missing)$objcopy --remove-section="$section" \
				"$output/final.elf" "$output/$kind.elf";;
			empty)$objcopy --update-section="$section=$output/empty.bin" \
				"$output/final.elf" "$output/$kind.elf";;
		esac
		if [ -x "$old_checker" ];then
			set -- "python3 $top/utils/check-symtab-layout.py" "$old_checker"
		else
			set -- "python3 $top/utils/check-symtab-layout.py"
		fi
		for checker in "$@";do
			if $checker "$output/thin.elf" "$output/$kind.elf" \
				"$output/table.bin" >"$output/$kind.log" 2>&1;then
				echo "layout check accepted $kind $section" >&2
				exit 1
			fi
			grep -Fq "$section $kind" "$output/$kind.log"||{
				cat "$output/$kind.log" >&2
				exit 1
			}
		done
	done
done

table_size=$(wc -c < "$output/table.bin")
if [ "$table_size" -le 2097152 ];then
	echo "symtab generator did not produce its expected large table" >&2
	exit 1
fi

expect_failure(){
	name=$1
	shift
	if python3 "$top/utils/check-symtab-layout.py" "$@" \
		>"$output/$name.log" 2>&1;then
		echo "layout check accepted $name" >&2
		exit 1
	fi
	grep -Fq "symtab layout did not converge:" "$output/$name.log"||{
		cat "$output/$name.log" >&2
		exit 1
	}
	if grep -Fq "Traceback" "$output/$name.log";then
		cat "$output/$name.log" >&2
		exit 1
	fi
}

expect_old(){
	name=$1
	shift
	[ -x "$old_checker" ]||return 0
	if "$old_checker" "$@" >"$output/$name-old.log" 2>&1;then
		echo "old layout check accepted $name" >&2
		cat "$output/$name-old.log" >&2
		exit 1
	fi
}

# A moved boundary is produced by relinking the final image with a different
# load address: every *_start symbol keeps its name but changes its value.
sed 's/\. = 0x1000;/\. = 0x2000;/' "$output/symtab-input.ld" \
	>"$output/symtab-moved.ld"
$cc -Wl,--script="$output/symtab-moved.ld" -o "$output/moved.elf" \
	"$output/symtab-input.o" "$output/symtab-boundaries.o" \
	"$output/table.o" -nostdlib
expect_failure moved "$output/thin.elf" "$output/moved.elf" \
	"$output/table.bin"
expect_old moved "$output/thin.elf" "$output/moved.elf" \
	"$output/table.bin"
grep -Fq "moved from" "$output/moved.log"||{
	cat "$output/moved.log" >&2
	exit 1
}

: > "$output/short.bin"
expect_failure short-table "$output/thin.elf" "$output/final.elf" \
	"$output/short.bin"
expect_old short-table "$output/thin.elf" "$output/final.elf" \
	"$output/short.bin"
grep -Fq "differs from section size" "$output/short-table.log"||{
	cat "$output/short-table.log" >&2
	exit 1
}

# nm -n hides undefined, STT_FILE and STT_SECTION entries: a source file
# named ghost_start.c plus an undefined undef_start must not add boundaries.
# The final image resolves undef_start, but both checkers still ignore it.
cat > "$output/symtab-undef.S" <<'EOF'
.globl undef_start
.type undef_start, @function
.file "ghost_start.c"
EOF
$cc -c "$output/symtab-undef.S" -o "$output/symtab-undef.o"
$cc -Wl,--script="$output/symtab-input.ld" -o "$output/undef.elf" \
	"$output/symtab-input.o" "$output/symtab-boundaries.o" \
	"$output/symtab-placeholder.o" "$output/symtab-undef.o" -nostdlib
cat > "$output/symtab-undef-define.S" <<'EOF'
.globl undef_start
.set undef_start, 0x100e
EOF
$cc -c "$output/symtab-undef-define.S" -o "$output/symtab-undef-define.o"
$cc -Wl,--script="$output/symtab-input.ld" -o "$output/undef-final.elf" \
	"$output/symtab-input.o" "$output/symtab-boundaries.o" \
	"$output/symtab-undef-define.o" "$output/symtab-placeholder.o" \
	-nostdlib
"$gen_symtab" "$output/undef-final.elf" "$output/undef-table.bin"
cat > "$output/symtab-undef-table.S" <<'EOF'
.section .symbols,"a"
.globl symbols
symbols:
.incbin "TABLE"
.size symbols, .-symbols
EOF
sed "s|TABLE|$output/undef-table.bin|" "$output/symtab-undef-table.S" \
	>"$output/symtab-undef-table-path.S"
$cc -c "$output/symtab-undef-table-path.S" -o "$output/undef-table.o"
$cc -Wl,--script="$output/symtab-input.ld" -o "$output/undef-final.elf" \
	"$output/symtab-input.o" "$output/symtab-boundaries.o" \
	"$output/symtab-undef-define.o" "$output/undef-table.o" -nostdlib
python3 "$top/utils/check-symtab-layout.py" \
	"$output/undef.elf" "$output/undef-final.elf" \
	"$output/undef-table.bin"
if [ -x "$old_checker" ];then
	"$old_checker" "$output/undef.elf" "$output/undef-final.elf" \
		"$output/undef-table.bin"
fi

# A same-named definition at a higher address in the final link is ignored:
# nm -n reports only the first (smallest) occurrence for each name.
cat > "$output/symtab-dup.S" <<'EOF'
.local dup_start
.type dup_start, @function
.set dup_start, 0x1000
EOF
$cc -c "$output/symtab-dup.S" -o "$output/symtab-dup.o"
cat > "$output/symtab-dup-extra.S" <<'EOF'
.local dup_start
.type dup_start, @function
.set dup_start, 0x9000
EOF
$cc -c "$output/symtab-dup-extra.S" -o "$output/symtab-dup-extra.o"
$cc -Wl,--script="$output/symtab-input.ld" -o "$output/dup.elf" \
	"$output/symtab-input.o" "$output/symtab-boundaries.o" \
	"$output/symtab-placeholder.o" "$output/symtab-dup.o" -nostdlib
$cc -Wl,--script="$output/symtab-input.ld" -o "$output/dup-final.elf" \
	"$output/symtab-input.o" "$output/symtab-boundaries.o" \
	"$output/symtab-dup.o" "$output/symtab-dup-extra.o" \
	"$output/symtab-placeholder.o" -nostdlib
"$gen_symtab" "$output/dup-final.elf" "$output/dup-table.bin"
cat > "$output/symtab-dup-table.S" <<'EOF'
.section .symbols,"a"
.globl symbols
symbols:
.incbin "TABLE"
.size symbols, .-symbols
EOF
sed "s|TABLE|$output/dup-table.bin|" "$output/symtab-dup-table.S" \
	>"$output/symtab-dup-table-path.S"
$cc -c "$output/symtab-dup-table-path.S" -o "$output/dup-table.o"
$cc -Wl,--script="$output/symtab-input.ld" -o "$output/dup-final.elf" \
	"$output/symtab-input.o" "$output/symtab-boundaries.o" \
	"$output/symtab-dup.o" "$output/symtab-dup-extra.o" \
	"$output/dup-table.o" -nostdlib
python3 "$top/utils/check-symtab-layout.py" \
	"$output/dup.elf" "$output/dup-final.elf" "$output/dup-table.bin"
if [ -x "$old_checker" ];then
	"$old_checker" "$output/dup.elf" "$output/dup-final.elf" \
		"$output/dup-table.bin"
fi

# Truncated ELF inputs must report the usual convergence failure, never a
# Python traceback; the old checker simply rejects them too.
head -c 5 "$output/thin.elf" > "$output/truncated.elf"
expect_failure truncated "$output/truncated.elf" "$output/final.elf" \
	"$output/table.bin"
head -c 60 "$output/thin.elf" > "$output/truncated.elf"
expect_failure truncated60 "$output/truncated.elf" "$output/final.elf" \
	"$output/table.bin"

# A directory is not a regular table; the size check must fail after the
# boundary checks, with the same convergence failure prefix.
expect_failure table-dir "$output/thin.elf" "$output/final.elf" "$output"
grep -Fq "not a regular file" "$output/table-dir.log"||{
	cat "$output/table-dir.log" >&2
	exit 1
}

# A damaged section header table must also report the usual failure prefix.
cp "$output/thin.elf" "$output/corrupt.elf"
printf '\377\377' | dd of="$output/corrupt.elf" bs=1 seek=60 conv=notrunc \
	status=none
expect_failure corrupt "$output/corrupt.elf" "$output/final.elf" \
	"$output/table.bin"

echo "symtab layout selftest passed"
