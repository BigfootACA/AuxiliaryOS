include $(TOPDIR)/kernel/arch/Makefile
include $(TOPDIR)/kernel/drivers/Makefile
include $(TOPDIR)/kernel/network/Makefile
include $(TOPDIR)/kernel/video/Makefile
include $(TOPDIR)/kernel/kernel/Makefile
include $(TOPDIR)/kernel/kexec/Makefile
include $(TOPDIR)/kernel/lib/Makefile
include $(TOPDIR)/kernel/security/mac/fixtures.mk
include $(TOPDIR)/kernel/fs/Makefile
include $(TOPDIR)/kernel/tty/Makefile
include $(TOPDIR)/kernel/task/Makefile
include $(TOPDIR)/kernel/ns/Makefile
include $(TOPDIR)/kernel/security/Makefile
include $(TOPDIR)/kernel/ipc/Makefile
include $(TOPDIR)/kernel/exec/Makefile
include $(TOPDIR)/kernel/mm/Makefile
include $(TOPDIR)/kernel/media/Makefile
include $(TOPDIR)/kernel/dma/Makefile
include $(TOPDIR)/kernel/virt/Makefile
include $(TOPDIR)/kernel/tests/Makefile
include $(TOPDIR)/kernel/uefi/Makefile
include $(TOPDIR)/kernel/firmware/tables/Makefile
include $(TOPDIR)/kernel/firmware/machine/Makefile
include $(TOPDIR)/kernel/firmware/acpi/Makefile
include $(TOPDIR)/kernel/module/Makefile

kernel-ldflags := $(LDFLAGS) \
	-shared -static \
	$(call gcc-only,-Xlinker --no-warn-rwx-segments) \
	-Wl,--build-id=none \
	-Wl,--export-dynamic \
	-Wl,-z,notext

$(O)/kernel.a: $(target-kernel)

kernel-arch-makefile := $(TOPDIR)/kernel/arch/$(ARCH)/Makefile
ifneq ($(filter riscv64 riscv32,$(ARCH)),)
kernel-arch-makefile := $(TOPDIR)/kernel/arch/riscv/Makefile
endif
$(O)/kernel.sym.cmd: $(O)/kernel.a $(TOPDIR)/kernel/Makefile $(kernel-arch-makefile) $(KCONFIG_AUTOCONFIG)
	@mkdir -p $$(dirname $@)
	@echo "  GEN     $$(realpath --relative-to=$(O) $@)"
	@rm -f $@
	@for i in $(required-symbols);do\
		echo "-Wl,-u,$${i}";\
	done >> "$@"
	@$(NM) $(nm-plugin-flags) "$<" | awk '$$3 ~ "^_initdata.*"{print "-Wl,-u,"$$3}' >> "$@"

$(O)/kernel/kernel/symbols.S.o: $(TOPDIR)/kernel/kernel/symbols.S \
	$(O)/include/config.h $(O)/utils/print-folder $(build-options-stamp)
	@mkdir -p $$(dirname $@)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@$(CC) -MMD $(default-incs) $(default-ccflags) -D_ASM_FILE -c $< -o $@

$(O)/kernel/kernel/ksymtab.S.o: $(TOPDIR)/kernel/kernel/ksymtab.S \
	$(O)/ksymtab.bin $(O)/include/config.h $(O)/utils/print-folder $(build-options-stamp)
	@mkdir -p $$(dirname $@)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@$(CC) -MMD $(default-incs) $(default-ccflags) -D_ASM_FILE \
		-DKSMTAB='"$(O)/ksymtab.bin"' -c $< -o $@

$(O)/kernel.thin.elf: $(O)/kernel.a $(target-kernel-bootstrap) \
	$(O)/kernel/kernel/symbols.S.o $(LDS) $(O)/kernel.sym.cmd
	@mkdir -p $$(dirname $@)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) \
		$(default-ccflags) \
		$(default-ldflags) \
		$(kernel-ldflags) \
		@$(O)/kernel.sym.cmd \
		-Wl,--script=$(LDS) \
		$(target-kernel-bootstrap) \
		$(O)/kernel/kernel/symbols.S.o \
		$(O)/kernel.a \
		$(default-libs) \
		-o $@

$(O)/kernel.elf: $(O)/kernel.thin.elf $(O)/kernel.a \
	$(target-kernel-bootstrap) $(LDS) $(O)/kernel.sym.cmd \
	$(O)/kernel/kernel/ksymtab.S.o
	@mkdir -p $$(dirname $@)
	@rm -f $@ $@.tmp
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CCLD) \
		$(default-ccflags) \
		$(default-ldflags) \
		$(kernel-ldflags) \
		@$(O)/kernel.sym.cmd \
		-Wl,--script=$(LDS) \
		$(target-kernel-bootstrap) \
		$(O)/kernel/kernel/ksymtab.S.o \
		$(O)/kernel.a \
		$(default-libs) \
		-o $@.tmp
	@python3 $(TOPDIR)/utils/check-symtab-layout.py \
		$(O)/kernel.thin.elf $@.tmp $(O)/ksymtab.bin
	@python3 $(TOPDIR)/utils/check-kernel-relocations.py $@.tmp
	@mv -f $@.tmp $@
	@size $@

kernel-image-check := $(TOPDIR)/utils/check-kernel-image-size.py
$(O)/kernel.kern: $(O)/kernel.elf $(KCONFIG_AUTOCONFIG) $(kernel-image-check)
	@mkdir -p $$(dirname $@)
	@echo "  OBJCOPY $$(realpath --relative-to=$(O) $@)"
	@$(OBJCOPY) -O binary -S $< $@
	@python3 -B $(kernel-image-check) $@ $(KCONFIG_AUTOCONFIG) || { rm -f $@; exit 1; }
	@ls -lh $@

.PHONY: check-kernel-image-size
check-kernel-image-size: $(O)/kernel.kern
	@python3 -B $(kernel-image-check) $< $(KCONFIG_AUTOCONFIG)

all kernel.kern kernel: check-kernel-image-size
$(O)/kernel.kern.gz: | check-kernel-image-size

$(O)/ksymtab.bin: $(O)/kernel.thin.elf $(O)/utils/gen-symtab
	@mkdir -p $$(dirname $@)
	@echo "  GEN    $$(realpath --relative-to=$(O) $@)"
	@$(O)/utils/gen-symtab \
		$(O)/kernel.thin.elf \
		$(O)/ksymtab.bin

kernel.kern: $(O)/kernel.kern
	$(output-link)

kernel.elf: $(O)/kernel.elf
	$(output-link)

kernel.gz: $(O)/kernel.gz
	$(output-link)

kernel: $(O)/kernel.kern

gdb: kernel.elf
	$(CROSS_COMPILE)gdb \
		-x $(TOPDIR)/utils/gdb.py \
		-ex='target remote 127.0.0.1:1234' \
		$(O)/kernel.elf

qemu: $(target-qemu)
	@$(QEMU) \
		$(default-qemu-flags) \
		-s -serial stdio

.PHONY: kernel
