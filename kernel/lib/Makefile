include $(TOPDIR)/kernel/lib/stdc/Makefile
include $(TOPDIR)/kernel/lib/compress/Makefile
include $(TOPDIR)/kernel/lib/image/Makefile
include $(TOPDIR)/kernel/lib/uefi-decompress/Makefile
include $(TOPDIR)/kernel/lib/boot-fdt/Makefile
target-kernel-lib += $(O)/kernel/lib/errseq.c.o
target-kernel-lib += $(O)/kernel/lib/xarray.c.o
$(O)/kernel/lib/builtin.a: $(target-kernel-lib)
target-kernel += $(O)/kernel/lib/builtin.a
