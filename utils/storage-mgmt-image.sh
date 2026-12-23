#!/bin/sh
# Prepare disposable virtio-blk and UFS logical units for discard tests.
set -eu

out=$1
mkdir -p "$out"
truncate -s 64M "$out/storage-virtio.img"
printf 'label: gpt\nstart=2048,size=32768,name="storage-virtio"\nstart=34816,size=4096,name="persist"\n' |
	sfdisk --quiet --sector-size 512 "$out/storage-virtio.img"

truncate -s 16M "$out/storage-mbr.img"
printf 'label: dos\nstart=2048,size=8192,type=83\n' |
	sfdisk --quiet --sector-size 512 "$out/storage-mbr.img"

truncate -s 16M "$out/storage-err.img"
printf 'label: gpt\nstart=2048,size=8192,name="storage-err"\n' |
	sfdisk --quiet --sector-size 512 "$out/storage-err.img"
printf 'storage-err-rollback-pattern' |
	dd of="$out/storage-err.img" bs=1 seek=1048576 conv=notrunc status=none
# Every write has to fail: a failed cached write is tried again block by block.
cat >"$out/storage-err.conf" <<'EOF'
[inject-error]
event = "write_aio"
iotype = "write"
errno = "5"
once = "off"
EOF

truncate -s 64M "$out/storage-ufs.img"
printf 'label: gpt\nstart=256,size=8192,name="storage-ufs"\n' |
	sfdisk --quiet --sector-size 4096 "$out/storage-ufs.img"

truncate -s 32M "$out/storage-ro.img"
