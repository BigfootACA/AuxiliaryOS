include $(TOPDIR)/utils/fixtures/fdt-shape/Makefile

# The ABI test keeps a value in a fixed register across setjmp and longjmp;
# GCC cannot prove that it survives and warns although the register is saved.
target-flags-utils-x86_64-abi.c.o += $(call gcc-only,-Wno-clobbered)

$(O)/utils/dump-log: $(TOPDIR)/utils/dump-log.c
	@mkdir -p $$(dirname $@)
	@echo "  HOSTCC  $$(realpath --relative-to=$(O) $@)"
	@$(HOSTCC) -I$(TOPDIR)/include -I$(TOPDIR)/include/arch/$(if $(filter riscv64 riscv32,$(ARCH)),riscv,$(ARCH)) -Wall -Wextra -Werror $^ -o $@

dump-log: $(O)/utils/dump-log

$(O)/utils/gen-symtab: $(TOPDIR)/utils/gen-symtab.c $(TOPDIR)/libc/crypt/crc32.c
	@mkdir -p $$(dirname $@)
	@echo "  HOSTCC  $$(realpath --relative-to=$(O) $@)"
	@$(HOSTCC) -I$(TOPDIR)/include -Wall -Wextra -Werror $^ -lelf -o $@

gen-symtab: $(O)/utils/gen-symtab

symtab-layout-selftest: $(O)/utils/gen-symtab
	@HOSTCC="$(HOSTCC)" OBJCOPY="$(OBJCOPY)" OBJDUMP="$(OBJDUMP)" NM="$(NM)" \
		sh $(TOPDIR)/utils/symtab-layout-selftest.sh $(TOPDIR) \
		$(O)/symtab-layout-selftest $(O)/utils/gen-symtab

$(O)/utils/print-folder: $(TOPDIR)/utils/print-folder.c
	@mkdir -p $$(dirname $@)
	@echo "  HOSTCC  $$(realpath --relative-to=$(O) $@)"
	@$(HOSTCC) -I$(TOPDIR)/include -Wall -Wextra -Werror $^ -lelf -o $@

print-folder: $(O)/utils/print-folder

$(O)/utils/gen-bootlogo: $(TOPDIR)/utils/gen-bootlogo.c
	@mkdir -p $$(dirname $@)
	@echo "  HOSTCC  $$(realpath --relative-to=$(O) $@)"
	@$(HOSTCC) -I$(TOPDIR)/libs/nanosvg/upstream/src -Wall -Wextra -Werror \
		-Wno-unused-parameter -Wno-sign-compare -Wno-unused-but-set-variable $^ -lm -o $@

gen-bootlogo: $(O)/utils/gen-bootlogo

$(O)/utils/smbios-from-dt: $(TOPDIR)/utils/smbios-from-dt.c \
	$(TOPDIR)/kernel/firmware/tables/smbios-dt.c \
	$(TOPDIR)/kernel/firmware/tables/smbios-generate.c \
	$(TOPDIR)/kernel/firmware/tables/smbios-schema.h
	@mkdir -p $$(dirname $@)
	@echo "  HOSTCC  $$(realpath --relative-to=$(O) $@)"
	@$(HOSTCC) -DSMBIOS_HOST -idirafter $(TOPDIR)/include \
		-idirafter $(TOPDIR)/libs/libfdt/upstream/libfdt \
		-Wall -Wextra -Werror $(filter %.c,$^) -lfdt -o $@

smbios-from-dt: $(O)/utils/smbios-from-dt

$(O)/utils/smbios-dt-selftest: $(TOPDIR)/kernel/tests/task/smbios-dt-selftest.c \
	$(TOPDIR)/kernel/firmware/tables/smbios-dt.c $(TOPDIR)/kernel/firmware/tables/smbios-schema.h \
	$(TOPDIR)/kernel/firmware/tables/smbios-generate.c
	@mkdir -p $(@D)
	@$(HOSTCC) -DSMBIOS_HOST -idirafter $(TOPDIR)/include -Wall -Wextra -Werror $(filter %.c,$^) -lfdt -o $@

smbios-dt-selftest: $(O)/utils/smbios-dt-selftest $(O)/kernel/tests/task/smbios-baseline-root.dtb
	@$< $(O)/kernel/tests/task/smbios-baseline-root.dtb $(TOPDIR)/kernel/tests/task/smbios-baseline.bin

EDK2_INCLUDE ?= /mnt/edk2/MdePkg/Include
$(O)/utils/smbios-edk2-check: $(TOPDIR)/utils/smbios-edk2-check.c
	@mkdir -p $(@D)
	@$(HOSTCC) -I$(EDK2_INCLUDE) -Wall -Wextra -Werror $< -o $@

smbios-edk2-check: $(O)/utils/smbios-edk2-check
	@$<

utils: dump-log gen-symtab print-folder smbios-from-dt
include $(TOPDIR)/utils/efi-fixtures/Makefile
include $(TOPDIR)/utils/libc-memory/Makefile
include $(TOPDIR)/utils/launcher-xml/Makefile
include $(TOPDIR)/utils/zipfs/Makefile
include $(TOPDIR)/utils/efi-profile/Makefile
ifeq ($(ARCH),arm64)
include $(TOPDIR)/utils/kvm-linux/Makefile
endif
$(O)/utils/kvm-abi-linux: $(TOPDIR)/utils/kvm-abi.c
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu23 -Wall -Wextra -Werror $< -o $@

$(O)/utils/kvm-abi-repo: $(TOPDIR)/utils/kvm-abi.c $(TOPDIR)/include/stdc/linux/kvm.h \
	$(TOPDIR)/include/arch/arm64/asm/kvm.h $(TOPDIR)/include/arch/arm64/asm/ptrace.h $(TOPDIR)/include/stdc/linux/psci.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=gnu23 -Wall -Wextra -Werror -I$(TOPDIR)/include/stdc -I$(TOPDIR)/include/arch/arm64 -I$(TOPDIR)/include $< -o $@
