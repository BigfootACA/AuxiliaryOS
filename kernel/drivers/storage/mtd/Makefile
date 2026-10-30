include $(TOPDIR)/kernel/drivers/storage/mtd/core/Makefile
include $(TOPDIR)/kernel/drivers/storage/mtd/spinand/Makefile
include $(TOPDIR)/kernel/drivers/storage/mtd/w25q/Makefile
target-kernel-drivers-storage-mtd += $(O)/kernel/drivers/storage/mtd/mtd-partition.c.o
target-kernel-drivers-storage-mtd += $(O)/kernel/drivers/storage/mtd/mtd-objects.c.o
target-kernel-drivers-storage-mtd += $(O)/kernel/drivers/storage/mtd/ofpart.c.o
target-kernel-drivers-storage-mtd += $(O)/kernel/drivers/storage/mtd/ram.c.o
target-kernel-drivers-storage-mtd += $(O)/kernel/drivers/storage/mtd/cfi.c.o
target-kernel-drivers-storage-mtd += $(O)/kernel/drivers/storage/mtd/w25q/builtin.a
$(O)/kernel/drivers/storage/mtd/builtin.a: $(target-kernel-drivers-storage-mtd)
target-kernel-drivers-storage += $(O)/kernel/drivers/storage/mtd/builtin.a
