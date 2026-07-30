DEVICE ?= device
DTB ?= $(O)/$(DEVICE).dtb
default-qemu-flags += -dtb $(DTB)
default-qemu-flags += -kernel $(O)/kernel.kern
default-qemu-flags += -initrd $(O)/initramfs.cpio
default-qemu-flags += -append "loglevel=7"
target-qemu += $(DTB)
target-qemu += $(O)/kernel.kern
target-qemu += $(O)/initramfs.cpio

$(O)/device.dtb: .FORCE
	@echo "  QEMU    $$(realpath --relative-to=$(O) $@)"
	@rm -f "$@.raw"
	@$(QEMU) \
		-machine $(QEMU_MACHINE) \
		-machine dumpdtb="$@.raw" \
		-accel $(QEMU_ACCEL) \
		-cpu $(QEMU_CPU) \
		-smp $(QEMU_SMP) \
		-m $(QEMU_MEMORY) \
		-display none
	@dtc -I dtb -O dtb -o "$@" "$@.raw"
	@rm -f "$@.raw"

device.dtb: $(O)/device.dtb
	@[ -f "$@" ]||ln -s "$<" "$@"

$(O)/kernel.itb: $(O)/kernel.its $(DTB) $(O)/kernel.gz
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  ITB     $${DST}"
	@mkimage -f "$<" "$@"

$(O)/kernel.its: $(TOPDIR)/kernel/arch/arm64/link/linux/kernel.its.in
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  IN      $${DST}"
	@sed \
		-e "s%@SRCDIR@%$(TOPDIR)%g" \
		-e "s%@OUTDIR@%$(O)%g" \
		-e "s%@DTB@%$(DTB)%g" \
		< "$<" > "$@"

kernel.itb: $(O)/kernel.itb
	@[ -f "$@" ]||ln -s $< $@

target-kernel-arch-arm64-link-linux += $(O)/kernel/arch/arm64/link/linux/header.S.o
$(O)/kernel/arch/arm64/link/linux/builtin.a: $(target-kernel-arch-arm64-link-linux)
target-kernel-arch-arm64-link += $(O)/kernel/arch/arm64/link/linux/builtin.a
required-symbols += linux_head
