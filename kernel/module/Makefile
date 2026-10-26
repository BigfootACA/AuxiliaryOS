ifeq ($(CONFIG_MODULES),y)
target-kernel += $(O)/kernel/module/core.c.o
target-kernel += $(O)/kernel/module/elf.c.o
target-kernel += $(O)/kernel/module/reloc.c.o
target-kernel += $(O)/kernel/module/bus.c.o
target-kernel += $(O)/kernel/module/exports.c.o
endif

ifeq ($(CONFIG_MODULE_SELFTEST),y)
target-kernel += $(O)/kernel/module/selftest.c.o
target-kernel += $(O)/kernel/module/usb-selftest.c.o
	module-names += module-base module-user module-missing module-nongpl module-usb \
		module-failed module-compat module-dual module-libc module-bad-depends module-duplicate \
		module-dependent
	module-objects-module-base := $(O)/kernel/module/tests/base.c.o
	module-objects-module-user := $(O)/kernel/module/tests/user.c.o
	module-objects-module-missing := $(O)/kernel/module/tests/missing.c.o
	module-objects-module-nongpl := $(O)/kernel/module/tests/nongpl.c.o
	module-objects-module-usb := $(O)/kernel/module/tests/usb.c.o
	module-objects-module-failed := $(O)/kernel/module/tests/failed.c.o
	module-objects-module-compat := $(O)/kernel/module/tests/compat.c.o
	module-objects-module-dual := $(O)/kernel/module/tests/dual.c.o
	module-objects-module-libc := $(O)/kernel/module/tests/libc.c.o
	module-objects-module-bad-depends := $(O)/kernel/module/tests/bad-depends.c.o
	module-objects-module-duplicate := $(O)/kernel/module/tests/duplicate.c.o
	module-objects-module-dependent := $(O)/kernel/module/tests/dependent.c.o
target-flags-kernel-module-tests += -DMODULE -fno-lto -mcmodel=large
endif

module-vermagic-object := $(O)/kernel/module/tests/vermagic.c.o
module-common-objects := $(if $(module-names),$(module-vermagic-object))

define module-rule
$(O)/modules/$(1).ko: $$(module-objects-$(1)) $(module-common-objects) $(KCONFIG_AUTOCONFIG)
	@mkdir -p $$(@D)
	$(LD) -r --build-id=none -o $$@ $$(filter %.o,$$^)
endef
$(foreach name,$(module-names),$(eval $(call module-rule,$(name))))
module-binaries := $(addprefix $(O)/modules/,$(addsuffix .ko,$(module-names)))
$(foreach name,$(module-names),$(module-objects-$(name))): $(TOPDIR)/kernel/module/Makefile
$(module-vermagic-object): $(TOPDIR)/kernel/module/Makefile
module-aliases := $(O)/modules/modules.alias
module-symbols := $(O)/modules/modules.symbols

$(O)/utils/modpost: $(TOPDIR)/utils/modpost.c
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -Wall -Wextra -Werror $< -lelf -o $@

$(module-aliases) $(module-symbols) &: $(module-binaries) $(KCONFIG_AUTOCONFIG) $(TOPDIR)/kernel/module/Makefile $(O)/utils/modpost
	@mkdir -p $(O)/modules
	@set -e; : >$(module-aliases).new; : >$(module-symbols).new; \
	for name in $(module-names);do \
		$(O)/utils/modpost --aliases $(O)/modules/$$name.ko $$name >>$(module-aliases).new; \
		$(O)/utils/modpost --symbols $(O)/modules/$$name.ko $$name >>$(module-symbols).new; \
	done
	@mv $(module-aliases).new $(module-aliases)
	@mv $(module-symbols).new $(module-symbols)

.PHONY: modules modules_install
modules: $(module-binaries) $(module-aliases) $(module-symbols)
INSTALL_MOD_PATH ?= $(O)/rootfs
modules_install: modules
	@mkdir -p $(INSTALL_MOD_PATH)/lib/modules
	@cp $(module-aliases) $(module-symbols) $(module-binaries) $(INSTALL_MOD_PATH)/lib/modules/

$(O)/utils/module-reloc-test: $(TOPDIR)/kernel/module/reloc.c $(TOPDIR)/kernel/module/tests/reloc.c $(TOPDIR)/kernel/module/reloc.h
	@mkdir -p $(@D)
	$(HOSTCC) -std=gnu11 -Wall -Wextra -Werror $(filter %.c,$^) -o $@

.PHONY: module-reloc-test
module-reloc-test: $(O)/utils/module-reloc-test
	@$<
