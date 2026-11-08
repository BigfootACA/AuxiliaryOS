target-kernel-uefi-retained-image += $(O)/kernel/uefi/retained/image/wrappers.S.o
target-kernel-uefi-retained-image += $(O)/kernel/uefi/retained/image/dispatch.c.o
target-kernel-uefi-retained-image += $(O)/kernel/uefi/retained/image/memory.c.o
target-kernel-uefi-retained-image += $(O)/kernel/uefi/retained/image/clock.c.o
target-kernel-uefi-retained-image += $(O)/kernel/uefi/retained/image/variables.c.o
target-kernel-uefi-retained-image += $(O)/kernel/uefi/retained/image/virtual-map.c.o
target-kernel-uefi-retained-image += $(O)/kernel/uefi/retained/image/reset.c.o
target-kernel-uefi-retained-image += $(O)/kernel/uefi/retained/image/time-conversion.c.o

target-flags-kernel-uefi-retained-image := -fpie $(call gcc-only,-fplt) -fvisibility=hidden -fno-stack-protector -fno-builtin \
	$(call gcc-only,-fno-tree-loop-distribute-patterns) -mgeneral-regs-only -ffixed-x18
$(target-kernel-uefi-retained-image): kernel/uefi/retained/image/Makefile

$(O)/kernel/uefi/retained/image/time-conversion.c.o: kernel/uefi/lib/time-conversion.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      kernel/uefi/retained/image/time-conversion.c.o"
	@$(CC) $(default-incs) $(default-ccflags) $(default-cflags) $(target-flags-kernel-uefi-retained-image) -MMD -c $< -o $@

$(O)/kernel/uefi/retained/image.elf: $(target-kernel-uefi-retained-image) kernel/uefi/retained/image/image.lds
	@echo "  CCLD    kernel/uefi/retained/image.elf"
	@$(CC) $(default-ccflags) $(default-cflags) $(target-flags-kernel-uefi-retained-image) \
	-nostdlib -static $(call gcc-only,-no-pie) -Wl,--no-undefined -Wl,--build-id=none \
		-Wl,-T,kernel/uefi/retained/image/image.lds -Wl,-Map,$(O)/kernel/uefi/retained/image.map \
		$(target-kernel-uefi-retained-image) -o $@

$(O)/kernel/uefi/retained/image.bin: $(O)/kernel/uefi/retained/image.elf
	@$(OBJCOPY) -O binary -S $< $@
