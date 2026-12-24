include $(TOPDIR)/kernel/tests/mm/mm-selftest/Makefile
include $(TOPDIR)/kernel/tests/mm/memtest/Makefile
target-kernel-tests-mm += $(O)/kernel/tests/mm/cache-sync-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/xarray-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/file-reclaim-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/arm64-stage1-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/arm64-stage1-nv-selftest.c.o
ifeq ($(ARCH),arm64)
target-kernel-tests-mm += $(O)/kernel/tests/mm/shmem-uncached-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/arm64-memory-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/arm64-cache-fault-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/arm64-memory-instructions.S.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/arm64-atomic-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/arm64-atomic-instructions.S.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/arm64-mmu-boundary-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/arm64-mmu-bbm-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/arm64-mmu-failure-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/arm64-mmu-live-selftest.c.o
endif
target-kernel-tests-mm += $(O)/kernel/tests/mm/pinned-range-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/pinned-cache-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/pinned-protection-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/pinned-views-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/private-file-access-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/range-compaction-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/user-pages-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/mm-str-copy-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/vma-index-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/kreview-mm-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/writeback-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/numa-selftest/numa-selftest.c.o
ifneq ($(filter riscv64 riscv32,$(ARCH)),)
target-kernel-tests-mm += $(O)/kernel/tests/mm/riscv-trap-selftest.c.o
endif
ifeq ($(ARCH),riscv32)
target-kernel-tests-mm += $(O)/kernel/tests/mm/riscv-sv32-selftest.c.o
endif
ifeq ($(ARCH),riscv64)
target-kernel-tests-mm += $(O)/kernel/tests/mm/riscv-mmu-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/riscv-tlb-selftest.c.o
target-kernel-tests-mm += $(O)/kernel/tests/mm/riscv-tlb-probe.S.o
endif
