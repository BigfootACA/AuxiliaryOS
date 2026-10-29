#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
set -eu

thin=$1
final=$2
table=$3
NM=${NM:-nm}
OBJDUMP=${OBJDUMP:-objdump}

fail(){
	echo "symtab layout did not converge: $*" >&2
	exit 1
}

symbol_address(){
	"$NM" -n "$1" | awk -v name="$2" '$3==name{print "0x"$1;exit}'
}

for section in .setup.stack .setup.heap;do
	section_size=$("$OBJDUMP" -h "$final" | awk -v name="$section" \
		'$2==name{print "0x"$3;exit}')
	[ -n "$section_size" ]||fail "$section missing from final image"
	[ "$(printf '%u' "$section_size")" -gt 0 ]||fail \
		"$section empty in final image"
done

symbols=$("$NM" -n "$thin" | awk '$3 ~ /_start$/ {print $3}')
[ -n "$symbols" ]||fail "first link contains no section boundaries"
for symbol in $symbols;do
	thin_address=$(symbol_address "$thin" "$symbol")
	final_address=$(symbol_address "$final" "$symbol")
	[ -n "$thin_address" ]||fail "$symbol missing from first link"
	[ -n "$final_address" ]||fail "$symbol missing from final link"
	[ "$thin_address" = "$final_address" ]||fail \
		"$symbol moved from $thin_address to $final_address"
done

table_size=$(wc -c < "$table")
section_size=$("$OBJDUMP" -h "$final" | awk '$2==".symbols"{print "0x"$3;exit}')
[ -n "$section_size" ]||fail ".symbols missing from final image"
section_size=$(printf '%u' "$section_size")
[ "$table_size" = "$section_size" ]||fail \
	"table size $table_size differs from section size $section_size"
