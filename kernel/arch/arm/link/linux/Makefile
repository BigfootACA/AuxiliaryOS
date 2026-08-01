DTB ?= device.dtb
default-qemu-flags += -dtb $(DTB)
default-qemu-flags += -machine virt
default-qemu-flags += -cpu cortex-a7

$(O)/kernel.itb: $(O)/kernel.its $(DTB) $(O)/kernel.gz
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  ITB     $${DST}"
	@mkimage -f "$<" "$@"

$(O)/kernel.its: $(TOPDIR)/kernel/arch/arm/link/linux/kernel.its.in
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  IN      $${DST}"
	@sed \
		-e "s%@SRCDIR@%$(TOPDIR)%g" \
		-e "s%@OUTDIR@%$(O)%g" \
		-e "s%@DTB@%$(DTB)%g" \
		< "$<" > "$@"

kernel.itb: $(O)/kernel.itb
	@[ -f "$@" ]||ln -s $< $@

target-kernel-arch-arm-link-linux += $(O)/kernel/arch/arm/link/linux/header.S.o
$(O)/kernel/arch/arm/link/linux/builtin.a: $(target-kernel-arch-arm-link-linux)
target-kernel-arch-arm-link += $(O)/kernel/arch/arm/link/linux/builtin.a
required-symbols += linux_head
