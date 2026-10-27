ARCH_DIR = $(if $(filter riscv64 riscv32,$(ARCH)),riscv,$(ARCH))
include $(TOPDIR)/kernel/arch/$(ARCH_DIR)/Makefile
$(O)/kernel/arch/builtin.a: $(target-kernel-arch)
target-kernel += $(O)/kernel/arch/builtin.a
