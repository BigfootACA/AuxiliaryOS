include $(TOPDIR)/kernel/mm/arm64-stage1/Makefile
target-kernel-mm += $(target-kernel-mm-arm64-stage1)
target-kernel-mm += $(O)/kernel/mm/fdt.c.o
target-kernel-mm += $(O)/kernel/mm/unusable.c.o
target-kernel-mm += $(O)/kernel/mm/physical.c.o
target-kernel-mm += $(O)/kernel/mm/print.c.o
target-kernel-mm += $(O)/kernel/mm/init.c.o
target-kernel-mm += $(O)/kernel/mm/uefi.c.o
target-kernel-mm += $(O)/kernel/mm/early.c.o
include $(TOPDIR)/kernel/mm/numa/Makefile
target-kernel-mm += $(target-kernel-mm-numa)
include $(TOPDIR)/kernel/mm/mempolicy/Makefile
target-kernel-mm += $(target-kernel-mm-mempolicy)
include $(TOPDIR)/kernel/mm/page_alloc/Makefile
target-kernel-mm += $(target-kernel-mm-page_alloc)
target-kernel-mm += $(O)/kernel/mm/oom.c.o
target-kernel-mm += $(O)/kernel/mm/lmk.c.o
target-kernel-mm += $(O)/kernel/mm/swap.c.o
target-kernel-mm += $(O)/kernel/mm/slab.c.o
target-kernel-mm += $(O)/kernel/mm/fault.c.o
target-kernel-mm += $(O)/kernel/mm/filemap.c.o
target-kernel-mm += $(O)/kernel/mm/folio.c.o
target-kernel-mm += $(O)/kernel/mm/vmscan.c.o
target-kernel-mm += $(O)/kernel/mm/readahead.c.o
target-kernel-mm += $(O)/kernel/mm/diagnostics.c.o
target-kernel-mm += $(O)/kernel/mm/vmalloc.c.o
include $(TOPDIR)/kernel/mm/vma/Makefile
target-kernel-mm += $(target-kernel-mm-vma)
include $(TOPDIR)/kernel/mm/shmem/Makefile
target-kernel-mm += $(target-kernel-mm-shmem)
target-kernel-mm += $(O)/kernel/mm/heap.c.o
target-kernel-mm += $(O)/kernel/mm/writeback.c.o
target-kernel-mm += $(O)/kernel/mm/workingset.c.o
$(O)/kernel/mm/builtin.a: $(target-kernel-mm)
target-kernel += $(O)/kernel/mm/builtin.a
