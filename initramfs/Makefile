# Programs and base configuration are linked into kifs; this archive adds resources.
INITRAMFS_DIR := $(O)/initramfs.dir
TEST_INITRAMFS_DIR := $(O)/test-initramfs.dir
initramfs-locales := $(filter-out %/touch-test.mo %/screen-test.mo,$(user-mo-files))
test-locales := $(filter-out $(initramfs-locales),$(user-mo-files))
initramfs-deps := $(wildcard $(TOPDIR)/data/icons/*.svg) \
	$(filter-out $(TOPDIR)/user/touch-test/% $(TOPDIR)/user/screen-test/%,$(wildcard $(TOPDIR)/user/*/*.xml)) \
	$(initramfs-locales)
test-programs := confd-selftest logd-selftest ktest tcp-mass-stress ipcbus-bench ipcbus-stress touch-test screen-test \
	wifi-test crypto-test
ifeq ($(ARCH),arm64)
test-programs += kexec-test kvm-test kvm-linux-test
endif
test-units := $(filter-out $(addprefix $(TOPDIR)/user/esysmgr/units/,$(addsuffix .yaml,$(kifs-units))),\
	$(wildcard $(TOPDIR)/user/esysmgr/units/*.yaml $(TOPDIR)/user/esysmgr/units/*.json))
test-initramfs-deps := $(addprefix $(O)/user/,$(addsuffix .stripped.elf,$(test-programs))) \
	$(O)/kernel/tests/task/smbios-external.dtb \
	$(test-units) $(test-locales) $(wildcard $(TOPDIR)/user/touch-test/*.xml $(TOPDIR)/user/screen-test/*.xml)

$(O)/initramfs.cpio: $(initramfs-deps) $(TOPDIR)/initramfs/Makefile
	@mkdir -p $(@D)
	@echo "  CPIO    $$(realpath --relative-to=$(O) $@)"
	@rm -rf $(INITRAMFS_DIR)
	@mkdir -p $(INITRAMFS_DIR)/usr/share/icons/auxiliaryos
	@mkdir -p $(INITRAMFS_DIR)/usr/share/auxiliaryos/apps $(INITRAMFS_DIR)/usr/share/locale
	@cp $(TOPDIR)/data/icons/*.svg $(INITRAMFS_DIR)/usr/share/icons/auxiliaryos/
	@cp $(filter %.xml,$(initramfs-deps)) $(INITRAMFS_DIR)/usr/share/auxiliaryos/apps/
	@(cd $(O)/locale && cp --parents $(patsubst $(O)/locale/%,%,$(initramfs-locales)) $(INITRAMFS_DIR)/usr/share/locale/)
	@(cd $(INITRAMFS_DIR) && find . -mindepth 1 | sort | cpio --create --quiet --format=newc) > $@
	@ls -l $@

$(O)/test-initramfs.cpio: $(O)/initramfs.cpio $(test-initramfs-deps) $(TOPDIR)/initramfs/Makefile
	@echo "  CPIO    $$(realpath --relative-to=$(O) $@)"
	@rm -rf $(TEST_INITRAMFS_DIR)
	@mkdir -p $(TEST_INITRAMFS_DIR)/usr/bin $(TEST_INITRAMFS_DIR)/usr/lib/esysmgr/units
	@cp -r $(INITRAMFS_DIR)/. $(TEST_INITRAMFS_DIR)/
	@cp $(O)/kernel/tests/task/smbios-external.dtb $(TEST_INITRAMFS_DIR)/smbios-test.dtb
	@for app in $(test-programs);do cp $(O)/user/$$app.stripped.elf $(TEST_INITRAMFS_DIR)/usr/bin/$$app;done
	@cp $(test-units) $(TEST_INITRAMFS_DIR)/usr/lib/esysmgr/units/
	@cp $(filter %.xml,$(test-initramfs-deps)) $(TEST_INITRAMFS_DIR)/usr/share/auxiliaryos/apps/
	@(cd $(O)/locale && cp --parents $(patsubst $(O)/locale/%,%,$(test-locales)) $(TEST_INITRAMFS_DIR)/usr/share/locale/)
	@(cd $(TEST_INITRAMFS_DIR) && find . -mindepth 1 | sort | cpio --create --quiet --format=newc) > $@
	@ls -l $@

initramfs: $(O)/initramfs.cpio
test-initramfs.cpio: $(O)/test-initramfs.cpio
.PHONY: initramfs test-initramfs.cpio

target += $(O)/initramfs.cpio
