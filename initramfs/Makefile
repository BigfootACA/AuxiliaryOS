# Programs and base configuration are linked into kifs; this archive adds resources.
INITRAMFS_DIR := $(O)/initramfs.dir
TEST_INITRAMFS_DIR := $(O)/test-initramfs.dir
ADB_KEYS ?=
initramfs-options-stamp := $(O)/.initramfs-options
initramfs-options-value := ADB_KEYS=$(ADB_KEYS)
initramfs-icons := $(filter-out $(TOPDIR)/data/icons/lvgl-benchmark.svg,\
	$(wildcard $(TOPDIR)/data/icons/*.svg))
initramfs-locales := $(filter-out %/touch-test.mo %/screen-test.mo %/lvgl-benchmark.mo,\
	$(user-mo-files))
test-locales := $(filter-out $(initramfs-locales),$(user-mo-files))
initramfs-deps := $(initramfs-icons) \
	$(wildcard $(TOPDIR)/data/mime/packages/*.xml) \
	$(filter-out $(TOPDIR)/user/touch-test/% $(TOPDIR)/user/screen-test/% \
		$(TOPDIR)/user/lvgl-benchmark/% $(TOPDIR)/user/xml-demo/%,\
		$(wildcard $(TOPDIR)/user/*/*.xml)) \
	$(initramfs-locales) $(KCONFIG_AUTOCONFIG) $(libc-undefined-check)
ifneq ($(strip $(ADB_KEYS)),)
initramfs-adb-keys-deps := $(ADB_KEYS) $(TOPDIR)/utils/validate-adb-keys.py
endif
ifeq ($(CONFIG_MODULES),y)
initramfs-deps += $(module-binaries) $(module-aliases) $(module-symbols)
endif
test-programs := confd-selftest logd-selftest devctl-selftest busctl-scale-selftest sh-selftest portal-selftest \
	portal-overlay-test ktest tcp-mass-stress ipcbus-bench ipcbus-stress touch-test screen-test gfx2d-scene gui-gfx2d-bench \
	dlopen-selftest app-launcher-selftest desktop-shell-selftest \
	gui-simd-selftest gui-gfx2d-selftest gui-css-selftest gui-lvgl-selftest gui-xml-selftest wifi-test crypto-test compress-test lvgl-benchmark settings-selftest \
	btmgrd-selftest btmgrd-secret-selftest regedit-selftest \
	bcdedit-selftest hive-parsing \
	registry-editor-selftest window-manager-selftest boot-config-selftest sshd-session-test \
	image-selftest imaged-selftest gui-image-animation-selftest xml-demo-selftest pkgd-selftest
test-programs += confmgr-selftest confmgr-drop efi-bus-selftest
ifeq ($(CONFIG_FUSE_FS),y)
test-programs += fuse-api-test
endif
ifeq ($(ARCH),arm64)
test-programs += kexec-test kvm-test kvm-linux-test sve-selftest virt-vmm
endif
test-units := $(filter-out $(addprefix $(TOPDIR)/user/esysmgr/units/,$(addsuffix .yaml,$(kifs-units))),\
	$(wildcard $(TOPDIR)/user/esysmgr/units/*.yaml $(TOPDIR)/user/esysmgr/units/*.json))
ifneq ($(CONFIG_MODULES),y)
test-units := $(filter-out $(TOPDIR)/user/esysmgr/units/modules.yaml,$(test-units))
endif
test-initramfs-deps := $(addprefix $(O)/user/,$(addsuffix .stripped.elf,$(test-programs))) \
	$(O)/kernel/tests/task/smbios-external.dtb \
	$(test-units) $(test-locales) \
	$(TOPDIR)/data/icons/lvgl-benchmark.svg
test-initramfs-deps += $(wildcard $(TOPDIR)/tests/extpkg/fixtures/*.zip)
test-initramfs-deps += $(O)/user/pkgd.stripped.elf
script-test-sources := $(wildcard $(TOPDIR)/user/script/tests/*.js \
	$(TOPDIR)/user/script/tests/*.lua $(TOPDIR)/user/script/tests/*.py)
ifneq ($(tcc-target),)
script-test-sources += $(TOPDIR)/user/script/tests/common.c $(TOPDIR)/user/script/tests/allocation.c
test-initramfs-deps += $(O)/user/scriptd.stripped.elf
endif
test-initramfs-deps += $(script-test-sources)
ifneq ($(tcc-target),)
include $(TOPDIR)/libs/tinycc/sdk.mk
initramfs-deps += $(script-sdk-headers) $(O)/libs/tinycc/libtcc1.a $(TOPDIR)/libs/tinycc/sdk.mk \
	$(TOPDIR)/libs/tinycc/upstream/COPYING
endif

ifneq ($(script-wasm),)
initramfs-deps += $(TOPDIR)/libs/wamr/upstream/LICENSE \
	$(TOPDIR)/libs/wamr/upstream/ATTRIBUTIONS.md
endif
dlopen-plugins := libdlopen-plugin.so libdlopen-user.so libdlopen-tls.so
dlopen-plugins += libdlopen-bad.so
dlopen-support-plugins := libdlopen-dep.so libdlopen-scope-leaf.so
dlopen-support-plugins += libdlopen-scope-mid.so libdlopen-scope-root.so
dlopen-support-plugins += libdlopen-order-first.so libdlopen-order-second.so
dlopen-support-plugins += libdlopen-order-root.so libdlopen-shared-dep.so
dlopen-support-plugins += libdlopen-shared-a.so libdlopen-shared-b.so
test-initramfs-deps += $(addprefix $(O)/user/,$(dlopen-plugins)) \
	$(addprefix $(O)/user/,$(dlopen-support-plugins))

$(initramfs-options-stamp): .FORCE
	@mkdir -p $(@D)
	@printf '%s\n' '$(initramfs-options-value)' > $@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi

$(O)/initramfs.cpio: $(initramfs-deps) $(initramfs-adb-keys-deps) \
		$(initramfs-options-stamp) $(TOPDIR)/initramfs/Makefile
ifneq ($(strip $(ADB_KEYS)),)
	@python3 $(TOPDIR)/utils/validate-adb-keys.py "$(ADB_KEYS)"
endif
	@mkdir -p $(@D)
	@echo "  CPIO    $$(realpath --relative-to=$(O) $@)"
	@rm -rf $(INITRAMFS_DIR)
	@mkdir -p $(INITRAMFS_DIR)/usr/share/icons/auxiliaryos
	@mkdir -p $(INITRAMFS_DIR)/usr/share/auxiliaryos/apps $(INITRAMFS_DIR)/usr/share/locale
	@mkdir -p $(INITRAMFS_DIR)/usr/share/mime/packages
ifneq ($(strip $(ADB_KEYS)),)
	@mkdir -m 0700 -p "$(INITRAMFS_DIR)/etc/adb"
	@install -m 0600 "$(ADB_KEYS)" "$(INITRAMFS_DIR)/etc/adb/adb_keys"
endif
	@cp $(initramfs-icons) $(INITRAMFS_DIR)/usr/share/icons/auxiliaryos/
	@cp $(wildcard $(TOPDIR)/data/mime/packages/*.xml) $(INITRAMFS_DIR)/usr/share/mime/packages/
ifneq ($(tcc-target),)
	@mkdir -p $(INITRAMFS_DIR)/usr/lib/script/include/sys
	@cp $(filter-out %/sys/types.h,$(script-sdk-headers)) $(INITRAMFS_DIR)/usr/lib/script/include/
	@cp $(TOPDIR)/include/stdc/sys/types.h $(INITRAMFS_DIR)/usr/lib/script/include/sys/
	@cp $(O)/libs/tinycc/libtcc1.a $(INITRAMFS_DIR)/usr/lib/script/
	@mkdir -p $(INITRAMFS_DIR)/usr/share/licenses/tinycc
	@cp $(TOPDIR)/libs/tinycc/upstream/COPYING $(INITRAMFS_DIR)/usr/share/licenses/tinycc/
endif
ifneq ($(script-wasm),)
	@mkdir -p $(INITRAMFS_DIR)/usr/share/licenses/wamr
	@cp $(TOPDIR)/libs/wamr/upstream/LICENSE \
		$(TOPDIR)/libs/wamr/upstream/ATTRIBUTIONS.md $(INITRAMFS_DIR)/usr/share/licenses/wamr/
endif
	@cp $(filter $(TOPDIR)/user/%,$(filter %.xml,$(initramfs-deps))) \
		$(INITRAMFS_DIR)/usr/share/auxiliaryos/apps/
	@(cd $(O)/locale && cp --parents $(patsubst $(O)/locale/%,%,$(initramfs-locales)) $(INITRAMFS_DIR)/usr/share/locale/)
ifeq ($(CONFIG_MODULES),y)
	@mkdir -p $(INITRAMFS_DIR)/lib/modules
	@cp $(module-binaries) $(module-aliases) $(module-symbols) $(INITRAMFS_DIR)/lib/modules/
endif
	@(cd $(INITRAMFS_DIR) && find . -mindepth 1 | sort | cpio --create --quiet --format=newc) > $@
	@ls -l $@

$(O)/test-initramfs.cpio: $(O)/initramfs.cpio $(test-initramfs-deps) $(TOPDIR)/initramfs/Makefile
	@echo "  CPIO    $$(realpath --relative-to=$(O) $@)"
	@rm -rf $(TEST_INITRAMFS_DIR)
	@mkdir -p $(TEST_INITRAMFS_DIR)/usr/bin $(TEST_INITRAMFS_DIR)/usr/lib/esysmgr/units \
		$(TEST_INITRAMFS_DIR)/usr/lib/dlopen $(TEST_INITRAMFS_DIR)/.local/lib
	@mkdir -p $(TEST_INITRAMFS_DIR)/tests/extpkg/fixtures
	@cp $(filter %.zip,$(test-initramfs-deps)) $(TEST_INITRAMFS_DIR)/tests/extpkg/fixtures/
	@cp -r $(INITRAMFS_DIR)/. $(TEST_INITRAMFS_DIR)/
ifneq ($(strip $(ADB_KEYS)),)
	@chmod 0700 "$(TEST_INITRAMFS_DIR)/etc/adb"
	@chmod 0600 "$(TEST_INITRAMFS_DIR)/etc/adb/adb_keys"
endif
	@cp $(O)/kernel/tests/task/smbios-external.dtb $(TEST_INITRAMFS_DIR)/smbios-test.dtb
	@for app in $(test-programs);do cp $(O)/user/$$app.stripped.elf $(TEST_INITRAMFS_DIR)/usr/bin/$$app;done
	@cp $(O)/user/pkgd.stripped.elf $(TEST_INITRAMFS_DIR)/usr/bin/pkgd
	@for app in pkg pkgd-launch apphost pm am;do ln -sfn pkgd $(TEST_INITRAMFS_DIR)/usr/bin/$$app;done
	@cp $(O)/user/scriptd.stripped.elf $(TEST_INITRAMFS_DIR)/usr/bin/scriptd
	@for app in script script-check script-selftest script-ownership;do ln -sfn scriptd $(TEST_INITRAMFS_DIR)/usr/bin/$$app;done
	@cp $(test-units) $(TEST_INITRAMFS_DIR)/usr/lib/esysmgr/units/
	@cp $(O)/user/libdlopen-plugin.so $(O)/user/libdlopen-tls.so $(TEST_INITRAMFS_DIR)/usr/lib/
	@cp $(O)/user/libdlopen-bad.so $(TEST_INITRAMFS_DIR)/usr/lib/
	@cp $(addprefix $(O)/user/,$(dlopen-support-plugins)) \
		$(TEST_INITRAMFS_DIR)/usr/lib/dlopen/
	@cp $(O)/user/libdlopen-user.so $(TEST_INITRAMFS_DIR)/.local/lib/
	@mkdir -p $(TEST_INITRAMFS_DIR)/usr/share/script-tests
	@cp $(script-test-sources) $(TEST_INITRAMFS_DIR)/usr/share/script-tests/
	@cp $(filter $(TOPDIR)/data/icons/%,$(test-initramfs-deps)) \
		$(TEST_INITRAMFS_DIR)/usr/share/icons/auxiliaryos/
	@(cd $(O)/locale && cp --parents $(patsubst $(O)/locale/%,%,$(test-locales)) $(TEST_INITRAMFS_DIR)/usr/share/locale/)
	@(cd $(TEST_INITRAMFS_DIR) && find . -mindepth 1 | sort | cpio --create --quiet --format=newc) > $@
	@ls -l $@

$(O)/test-initramfs-concat.cpio: $(O)/test-initramfs.cpio \
		$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors.h \
		$(TOPDIR)/utils/build-concat-initramfs.py
	@echo "  CONCAT  $$(realpath --relative-to=$(O) $@)"
	@python3 $(TOPDIR)/utils/build-concat-initramfs.py $@ $< \
		$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors.h
	@ls -l $@

initramfs: $(O)/initramfs.cpio
test-initramfs.cpio: $(O)/test-initramfs.cpio
test-initramfs-concat.cpio: $(O)/test-initramfs-concat.cpio
.PHONY: initramfs test-initramfs.cpio test-initramfs-concat.cpio

target += $(O)/initramfs.cpio
