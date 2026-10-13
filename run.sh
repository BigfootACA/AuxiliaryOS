#!/bin/bash
set -ex
make O="$PWD/build-aarch64" ARCH=arm64 LTO=0 -j64
scp -C "$PWD/build-aarch64/kernel.kern" "$PWD/build-aarch64/initramfs.cpio" root@192.168.0.80:/tmp/
ssh root@192.168.0.80 bash -ex <<EOF
cd /tmp
( gzip < kernel.kern; cat fdt; ) > Image.gz-dtb
timeout 60 fastboot -s b7d483ce boot Image.gz-dtb initramfs.cpio --cmdline 'panic=10 earlycon=msm-geni,0xa84000'
EOF
