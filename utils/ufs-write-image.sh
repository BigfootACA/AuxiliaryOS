#!/bin/sh
# Prepare persistent UFS logical-unit images for the storage write cases.
set -eu

out=$1
mkdir -p "$out"

truncate -s 192M "$out/ufs-lu0.img"
printf 'label: gpt\nstart=256,size=24576,name="ufs-a"\nstart=24832,size=8192,name="ufs-b"\nstart=33792,size=8192,name="persist"\n' |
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

truncate -s 64M "$out/ufs-full.img"
printf 'label: gpt\nstart=256,size=8192,name="ufs-full"\n' |
	sfdisk --quiet --sector-size 4096 "$out/ufs-full.img"

cat >"$out/ufs-full.conf" <<'EOF'
[inject-error]
event = "write_aio"
errno = "28"
EOF

truncate -s 64M "$out/ufs-err2.img"
printf 'label: gpt\nstart=256,size=8192,name="ufs-err2"\n' |
	sfdisk --quiet --sector-size 4096 "$out/ufs-err2.img"
dd if=/dev/zero bs=1M count=32 2>/dev/null | tr '\000' '\132' |
	dd of="$out/ufs-err2.img" bs=1M seek=1 conv=notrunc 2>/dev/null

cat >"$out/ufs-err2.conf" <<'EOF2'
[inject-error]
event = "write_aio"
errno = "5"
sector = "2048"
once = "on"
EOF2

truncate -s 64M "$out/ufs-full2.img"
printf 'label: gpt\nstart=256,size=8192,name="ufs-full2"\n' |
	sfdisk --quiet --sector-size 4096 "$out/ufs-full2.img"
dd if=/dev/zero bs=1M count=32 2>/dev/null | tr '\000' '\132' |
	dd of="$out/ufs-full2.img" bs=1M seek=1 conv=notrunc 2>/dev/null

cat >"$out/ufs-full2.conf" <<'EOF2'
[inject-error]
event = "write_aio"
errno = "28"
sector = "2048"
once = "on"
EOF2
