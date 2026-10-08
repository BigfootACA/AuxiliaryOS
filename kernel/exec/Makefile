include $(TOPDIR)/kernel/exec/elf/Makefile
include $(TOPDIR)/kernel/exec/pe/Makefile
target-kernel-exec += $(O)/kernel/exec/loader.c.o
target-kernel-exec += $(O)/kernel/exec/binding.c.o
$(O)/kernel/exec/builtin.a: $(target-kernel-exec)
target-kernel += $(O)/kernel/exec/builtin.a
