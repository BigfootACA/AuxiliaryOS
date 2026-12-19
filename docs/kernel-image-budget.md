# Uncompressed boot image budget

`CONFIG_KERNEL_IMAGE_SIZE_MAX` limits the in-memory extent from the kernel
image load address through the last loadable section. The arm64 linker checks
this extent directly, including zero-filled gaps; it is independent of the
compressed file size. The SM8750 and QCS8750 configurations set the limit to
36 MiB to fit the bootloader's reserved kernel region.

`CONFIG_KERNEL_IMAGE_MAX_SIZE` limits the raw `kernel.kern`, including zero
filled gaps before later loadable sections. The build subtracts
`CONFIG_KERNEL_IMAGE_HEADROOM` before accepting an image. It checks both
newly generated images and existing images reached through the normal build
targets. A compressed image's file size does not establish whether it fits.
Set the maximum to zero for loaders without this restriction.

The SDM845 configuration uses a 51,904,512 byte buffer and reserves 4 MiB,
giving a 47,710,208 byte build budget. Qualcomm ABL LinuxLoader calculates
the gzip output capacity as `DeviceTreeLoadAddr - KernelLoadAddr`. The
2018 BootLinux implementation loads these addresses from its fixed build
configuration, relative to the RAM base:

| Region | Offset |
| --- | --- |
| Kernel | `0x00080000` |
| Device tree (`TagsAddress`) | `0x03200000` |
| Ramdisk | `0x03400000` |

Thus the capacity is `0x03200000 - 0x00080000 = 0x03180000`. The ramdisk
starts after the device tree and does not extend the gzip output buffer.
These values and the calculation are in `QcomModulePkg/QcomModulePkg.dec`
and `QcomModulePkg/Library/BootLib/BootLinux.c` at upstream reference
[`6fa55c08462558320c9838361315cab2364c5abc`](https://github.com/ArianK16a/android_bootable_bootloader_edk2/tree/6fa55c08462558320c9838361315cab2364c5abc).
`Decompress.c` reports `Output buffer full` when inflate exhausts that capacity.

The normal `run.sh` passes a gzip image with an appended FDT and a separate
ramdisk to `fastboot boot`. Fastboot creates the Android header internally;
there is no separate mkbootimg command or offset override in this script.
The header's default kernel, ramdisk and tags addresses are respectively
`0x10008000`, `0x11000000` and `0x10000100`. This LinuxLoader uses its own
fixed addresses for placement, rather than those header addresses. Changing
header offsets therefore does not increase this loader's output capacity.

The production SDM845 configuration keeps selftests disabled and places
the KIFS program and library tree in `/userspace` in the boot ramdisk.
This preserves the production KIFS inventory and hardware drivers while
moving userspace outside the decompression buffer. The configuration also
retains the Qualcomm rotator described by downstream device trees.
Use `full_defconfig` for the complete kernel test image; its larger selftest
inventory is separate from the production configuration.

Run `make O=<output> kernel-image-size-selftest` to check budget boundaries,
or `make O=<output> check-kernel-image-size` to check an existing build.
