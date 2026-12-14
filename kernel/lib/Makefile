include $(TOPDIR)/kernel/lib/stdc/Makefile
include $(TOPDIR)/kernel/lib/compress/Makefile
include $(TOPDIR)/kernel/lib/image/Makefile
include $(TOPDIR)/kernel/lib/uefi-decompress/Makefile
include $(TOPDIR)/kernel/lib/boot-fdt/Makefile
target-kernel-lib += $(O)/kernel/lib/errseq.c.o
target-kernel-lib += $(O)/kernel/lib/xarray.c.o
target-kernel-lib += $(O)/kernel/lib/crc32.c.o
ifeq ($(ARCH),arm64)
target-kernel-lib += $(O)/kernel/lib/crc32-arm64.c.o
endif
target-kernel-lib += $(O)/kernel/lib/lzo/lzo1x_compress.c.o
target-kernel-lib += $(O)/kernel/lib/lzo/lzo1x_compress_safe.c.o
target-kernel-lib += $(O)/kernel/lib/lzo/lzo1x_decompress_safe.c.o
target-kernel-lib += $(O)/kernel/lib/xxhash.c.o
$(O)/kernel/lib/builtin.a: $(target-kernel-lib)
target-kernel += $(O)/kernel/lib/builtin.a
