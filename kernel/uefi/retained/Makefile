ifeq ($(ARCH),arm64)
include $(TOPDIR)/kernel/uefi/retained/image/Makefile
target-kernel-uefi-retained += $(O)/kernel/uefi/retained/prepare.c.o
target-kernel-uefi-retained += $(O)/kernel/uefi/retained/blob.S.o
$(target-kernel-uefi-retained): kernel/uefi/retained/Makefile
$(O)/kernel/uefi/retained/blob.S.o: kernel/uefi/retained/blob.S $(O)/kernel/uefi/retained/image.bin $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      kernel/uefi/retained/blob.S.o"
	@$(CC) $(default-incs) $(default-ccflags) -D_ASM_FILE -Wa,-I$(O) -c $< -o $@
$(O)/kernel/uefi/retained/builtin.a: $(target-kernel-uefi-retained)
target-kernel-uefi += $(O)/kernel/uefi/retained/builtin.a
endif
