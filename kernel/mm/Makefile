include $(TOPDIR)/kernel/mm/arm64-stage1/Makefile
target-kernel-mm += $(target-kernel-mm-arm64-stage1)
target-kernel-mm += $(O)/kernel/mm/fdt.c.o
target-kernel-mm += $(O)/kernel/mm/physical.c.o
target-kernel-mm += $(O)/kernel/mm/print.c.o
target-kernel-mm += $(O)/kernel/mm/init.c.o
target-kernel-mm += $(O)/kernel/mm/uefi.c.o
target-kernel-mm += $(O)/kernel/mm/early.c.o
target-kernel-mm += $(O)/kernel/mm/page_alloc.c.o
target-kernel-mm += $(O)/kernel/mm/oom.c.o
target-kernel-mm += $(O)/kernel/mm/swap.c.o
target-kernel-mm += $(O)/kernel/mm/slab.c.o
target-kernel-mm += $(O)/kernel/mm/fault.c.o
target-kernel-mm += $(O)/kernel/mm/vmalloc.c.o
target-kernel-mm += $(O)/kernel/mm/vma.c.o
target-kernel-mm += $(O)/kernel/mm/heap.c.o
target-kernel-mm += $(O)/kernel/mm/selftest.c.o
target-kernel-mm += $(O)/kernel/mm/memtest.c.o
$(O)/kernel/mm/builtin.a: $(target-kernel-mm)
target-kernel += $(O)/kernel/mm/builtin.a
