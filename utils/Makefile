include $(TOPDIR)/utils/fixtures/fdt-shape/Makefile

.PHONY: secpolc secpolc-selftest

$(O)/utils/secpolc: $(TOPDIR)/utils/secpolc/secpolc.c \
	$(TOPDIR)/utils/secpolc/audit2allow.c \
	$(TOPDIR)/utils/secpolc/mbedtls-config.h \
	$(TOPDIR)/libs/cjson/upstream/cJSON.c \
	$(TOPDIR)/libs/cjson/upstream/cJSON.h \
	$(TOPDIR)/libs/mbedtls/upstream/library/sha256.c \
	$(TOPDIR)/libs/mbedtls/upstream/library/platform_util.c
	@mkdir -p $$(dirname $@)
	@echo "  HOSTCC  $$(realpath --relative-to=$(O) $@)"
	@$(HOSTCC) -std=c11 -Wall -Wextra -Werror \
		-I$(TOPDIR)/libs/cjson/upstream \
		-I$(TOPDIR)/libs/mbedtls/upstream/include \
		-DMBEDTLS_CONFIG_FILE='"$(TOPDIR)/utils/secpolc/mbedtls-config.h"' \
		$(filter %.c,$^) -o $@

secpolc: $(O)/utils/secpolc

secpolc-selftest: $(O)/utils/secpolc
	@mkdir -p $(O)/secpolc-tests
	@SECPOLC=$(O)/utils/secpolc TESTDIR=$(O)/secpolc-tests \
		python3 $(TOPDIR)/tests/secpolc/test_secpolc.py

$(O)/utils/seccomp-filter-test: $(TOPDIR)/utils/seccomp-filter-test.c \
	$(TOPDIR)/kernel/security/seccomp/filter.c \
	$(TOPDIR)/kernel/security/seccomp/seccomp-private.h \
	$(TOPDIR)/include/stdc/linux/filter.h $(TOPDIR)/include/stdc/linux/seccomp.h
	@mkdir -p $(@D)
	@$(HOSTCC) -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
		-include $(TOPDIR)/include/stdc/linux/filter.h \
		-include $(TOPDIR)/include/stdc/linux/seccomp.h \
		-fno-omit-frame-pointer $(filter %.c,$^) -o $@

seccomp-filter-test: $(O)/utils/seccomp-filter-test
	$<

$(O)/tests/linux-static/seccomp-probe: $(TOPDIR)/tests/linux-static/seccomp-probe.c
	@mkdir -p $(@D)
	@$(CROSS_COMPILE)gcc -static -O2 -Wall -Wextra -Werror $< -o $@

.PHONY: seccomp-filter-test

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
	@HOSTCC="$(HOSTCC)" OBJCOPY="objcopy" OLD_CHECKER= \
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
	$(TOPDIR)/utils/test-of-host.c $(TOPDIR)/utils/of-host.h \
	$(TOPDIR)/kernel/firmware/tables/smbios-dt.c \
	$(TOPDIR)/kernel/firmware/tables/smbios-generate.c \
	$(TOPDIR)/kernel/firmware/tables/smbios-schema.h
	@mkdir -p $$(dirname $@)
	@echo "  HOSTCC  $$(realpath --relative-to=$(O) $@)"
	@$(HOSTCC) -fshort-wchar -ffunction-sections -fdata-sections -Wno-sign-compare -Wno-unused-variable -DSMBIOS_HOST -include $(TOPDIR)/utils/of-host.h -idirafter $(TOPDIR)/include -idirafter $(TOPDIR)/include/stdc \
		-idirafter $(TOPDIR)/libs/libfdt/upstream/libfdt \
		-Wall -Wextra -Werror $(filter %.c,$^) -Wl,--gc-sections -lfdt -o $@

smbios-from-dt: $(O)/utils/smbios-from-dt

smbios-from-dt-selftest: $(O)/utils/smbios-from-dt
	@bash $(TOPDIR)/utils/smbios-from-dt-selftest.sh $<

$(O)/utils/smbios-dt-selftest: $(TOPDIR)/kernel/tests/task/smbios-dt-selftest.c \
	$(TOPDIR)/utils/test-of-host.c $(TOPDIR)/utils/of-host.h \
	$(TOPDIR)/kernel/firmware/tables/smbios-dt.c $(TOPDIR)/kernel/firmware/tables/smbios-schema.h \
	$(TOPDIR)/kernel/firmware/tables/smbios-generate.c
	@mkdir -p $(@D)
	@$(HOSTCC) -fshort-wchar -ffunction-sections -fdata-sections -Wno-sign-compare -Wno-unused-variable -DSMBIOS_HOST -include $(TOPDIR)/utils/of-host.h -idirafter $(TOPDIR)/include -idirafter $(TOPDIR)/include/stdc -Wall -Wextra -Werror $(filter %.c,$^) -Wl,--gc-sections -lfdt -o $@

smbios-dt-selftest: $(O)/utils/smbios-dt-selftest $(O)/kernel/tests/task/smbios-baseline-root.dtb
	@$< $(O)/kernel/tests/task/smbios-baseline-root.dtb $(TOPDIR)/kernel/tests/task/smbios-baseline.bin

pixel-format-selftest: $(O)/utils/pixel-format-selftest
	@$<

$(O)/utils/pixel-format-selftest: $(TOPDIR)/kernel/video/pixel-format.c \
	$(TOPDIR)/kernel/video/color/color.c \
	$(TOPDIR)/kernel/video/color/convertor.c \
	$(TOPDIR)/kernel/tests/video/pixel-format-selftest.c \
	$(TOPDIR)/utils/pixel-format-host.c $(TOPDIR)/utils/pixel-format-host.h \
	$(TOPDIR)/include/kernel/video/pixel-format.h
	@mkdir -p $(@D)
	@echo "  HOSTCC  $$(realpath --relative-to=$(O) $@)"
	@$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Werror -DPIXEL_FORMAT_HOST_TEST \
		-include $(TOPDIR)/utils/pixel-format-host.h \
		-I$(TOPDIR)/include -idirafter $(TOPDIR)/include/stdc $(filter %.c,$^) -o $@

.PHONY: pixel-format-selftest

EDK2_INCLUDE ?= /mnt/edk2/MdePkg/Include
$(O)/utils/smbios-edk2-check: $(TOPDIR)/utils/smbios-edk2-check.c
	@mkdir -p $(@D)
	@$(HOSTCC) -I$(EDK2_INCLUDE) -Wall -Wextra -Werror $< -o $@

smbios-edk2-check: $(O)/utils/smbios-edk2-check
	@$<

utils: dump-log gen-symtab print-folder smbios-from-dt

.PHONY: kernel-image-size-selftest
kernel-image-size-selftest:
	@python3 -B $(TOPDIR)/utils/test-kernel-image-size.py $(O)

include $(TOPDIR)/utils/efi-fixtures/Makefile

$(O)/utils/test-efi-image-return: $(TOPDIR)/utils/test-efi-image-return.c $(TOPDIR)/kernel/uefi/execution/image-return.h
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Werror $< -o $@

efi-image-return-selftest: $(O)/utils/test-efi-image-return
	$<
	O="$(O)" HOSTCC="$(HOSTCC)" python3 $(TOPDIR)/utils/test-efi-image-finish.py

efi-console-binding-selftest:
	@mkdir -p "$(O)"
	O="$(O)" HOSTCC="$(HOSTCC)" python3 $(TOPDIR)/utils/test-efi-console-binding.py

.PHONY: efi-console-binding-selftest

.PHONY: efi-image-return-selftest

$(O)/utils/test-efi-client: $(TOPDIR)/utils/test-efi-client.c $(TOPDIR)/user/efi/client.c $(TOPDIR)/libc/extend/ipcbus-value.c
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Werror -DUSER -ffunction-sections -fdata-sections \
		-idirafter $(TOPDIR)/include -idirafter $(TOPDIR)/include/stdc \
		-Wl,--gc-sections $^ -o $@

efi-client-selftest: $(O)/utils/test-efi-client
	$<

.PHONY: efi-client-selftest
include $(TOPDIR)/utils/libc-memory/Makefile
include $(TOPDIR)/utils/launcher-xml/Makefile
include $(TOPDIR)/utils/zipfs/Makefile
include $(TOPDIR)/utils/efi-profile/Makefile
include $(TOPDIR)/utils/security-fuzz/Makefile
include $(TOPDIR)/utils/policydb.mk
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
