# Relocating boot image stub

Loaders on some MSM8916 devices have a fixed, small low-memory window:

- kernel at `0x80080000`
- kernel tags/device tree at `0x81e00000`
- ramdisk at `0x82000000`

The kernel is copied to the kernel address after the device tree and before
the ramdisk, so an image larger than `0x1d80000` (29.5 MiB) overwrites the
device tree and a ramdisk placed at the documented address. The decompressed
kernel of this tree is about 49 MiB, so it cannot use that layout directly.

This directory builds a drop-in replacement "kernel" that the stock loader
accepts as an arm64 Image:

- a valid arm64 Image header (`text_offset` 0x80000, magic at 0x38) so the
  loader keeps the 64-bit load address;
- a small AArch64 entry stub that decompresses the payload into `0xa0000000`
  (above the tags and ramdisk windows);
- an LZ4 legacy-frame payload holding the real, uncompressed kernel Image.

The stub passes the loader's device tree pointer through to the real kernel
and forwards x1..x3 as zero, per the arm64 boot protocol. A 15 MiB payload
fits inside the 29.5 MiB window, so the loader never touches the tags or
ramdisk areas.

Build:

```
make -C utils/msm8916-boot-stub O=<outdir> KERNEL=<arm64 Image> [DTB=<dtb>]
```

With `DTB=` the device tree is embedded ahead of the payload and its offset
is written to `0x2c` of the Image header (`DTB_OFFSET`). Qualcomm loaders
that only accept an appended device tree inside the kernel pick it up from
there, copy it to the tags address and pass that copy to the stub, so the
stub and the real kernel see the patched device tree, not the embedded one.

The result, `<outdir>/stub.img`, is used as the kernel of an Android boot
image. `utils/test-msm8916-boot-stub.sh` boots the same layout under QEMU
with the exact hardware addresses (2 GiB guest RAM is required so that
`0x80080000` and `0xa0000000` are both mapped).
