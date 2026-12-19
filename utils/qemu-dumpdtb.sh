#!/bin/bash
set -eu
out=$1
shift
qemu=$1
shift
work=$(dirname "$out")/.qemu-dumpdtb-$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
machine=virt
args=()
while [ "$#" -gt 0 ];do
	option=$1
	shift
	case "$option" in
		-machine)
			[ "$#" -gt 0 ]||{ echo "missing -machine value" >&2;exit 2;}
			machine=$1
			shift;;
		-accel|-cpu)
			[ "$#" -gt 0 ]||{ echo "missing $option value" >&2;exit 2;}
			shift;;
		*)args+=("$option");;
	esac
done
"$qemu" "${args[@]}" -machine "$machine,dumpdtb=$work/dtb"
dtc -I dtb -O dtb -o "$out" "$work/dtb"
