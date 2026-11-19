#!/bin/sh
# Prepare persistent UFS logical-unit images for the storage write cases.
set -eu

out=$1
mkdir -p "$out"

truncate -s 192M "$out/ufs-lu0.img"
printf 'label: gpt\nstart=256,size=24576,name="ufs-a"\nstart=24832,size=8192,name="ufs-b"\n' |
	sfdisk --quiet --sector-size 4096 "$out/ufs-lu0.img"

truncate -s 64M "$out/ufs-lu1.img"
printf 'label: gpt\nstart=256,size=8192,name="ufs-c"\n' |
	sfdisk --quiet --sector-size 4096 "$out/ufs-lu1.img"

truncate -s 64M "$out/ufs-ro.img"
printf 'label: gpt\nstart=256,size=8192,name="ufs-ro"\n' |
	sfdisk --quiet --sector-size 4096 "$out/ufs-ro.img"

truncate -s 64M "$out/ufs-err.img"
printf 'label: gpt\nstart=256,size=8192,name="ufs-err"\n' |
	sfdisk --quiet --sector-size 4096 "$out/ufs-err.img"

cat >"$out/ufs-err.conf" <<'EOF'
[inject-error]
event = "write_aio"
errno = "5"
EOF
