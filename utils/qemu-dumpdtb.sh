#!/bin/bash
set -eu
out=$1
shift
work=$(dirname "$out")/.qemu-dumpdtb-$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
"$@" -machine dumpdtb="$work/dtb"
dtc -I dtb -O dtb -o "$out" "$work/dtb"
