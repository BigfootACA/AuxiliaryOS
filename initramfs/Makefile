# The archive adds resources and, when kifs is external, its userspace tree.
INITRAMFS_DIR := $(O)/initramfs.dir
TEST_INITRAMFS_DIR := $(O)/test-initramfs.dir
ADB_KEYS ?=
TEST_BUSYBOX ?=
TEST_CURL ?=
initramfs-options-stamp := $(O)/.initramfs-options
initramfs-options-value := ADB_KEYS=$(ADB_KEYS) TEST_FIXTURES=$(TEST_FIXTURES) TEST_PROVIDERS=$(TEST_PROVIDERS) XML_APPS=$(XML_APPS) LINUX_SRC=$(LINUX_SRC) QCOM_RPROC_DTS=$(QCOM_RPROC_DTS)
test-initramfs-options-stamp := $(O)/.test-initramfs-options
test-initramfs-options-value := TEST_BUSYBOX=$(TEST_BUSYBOX) TEST_CURL=$(TEST_CURL)
initramfs-icons := $(filter-out $(TOPDIR)/data/icons/lvgl-benchmark.svg,\
	$(wildcard $(TOPDIR)/data/icons/*.svg))
initramfs-locales := $(filter-out %/touch-test.mo %/screen-test.mo %/lvgl-benchmark.mo,\
	$(user-mo-files))
test-locales := $(filter-out $(initramfs-locales),$(user-mo-files))
initramfs-desktops := $(sort $(filter-out $(TOPDIR)/user/touch-test/% $(TOPDIR)/user/screen-test/% \
	$(TOPDIR)/user/lvgl-benchmark/% $(TOPDIR)/user/xml-demo/% \
	$(foreach app,$(system-apps-installed),$(TOPDIR)/user/$(app)/%),\
	$(wildcard $(TOPDIR)/user/*/*.desktop)))
initramfs-deps := $(initramfs-icons) \
	$(wildcard $(TOPDIR)/data/httpd/api/*) \
	$(wildcard $(TOPDIR)/data/httpd/www/*) \
	$(wildcard $(TOPDIR)/data/mime/packages/*.xml) \
	$(TOPDIR)/data/security/permissions \
	$(TOPDIR)/data/security/privapp-permissions \
	$(initramfs-desktops) \
	$(initramfs-locales) $(KCONFIG_AUTOCONFIG) $(libc-undefined-check)
initramfs-deps += $(kifs-userspace-deps)
ifeq ($(TEST_FIXTURES),1)
initramfs-deps += $(O)/kernel/tests/task/smbios-external.dtb
endif
ifneq ($(strip $(ADB_KEYS)),)
initramfs-adb-keys-deps := $(ADB_KEYS) $(TOPDIR)/utils/validate-adb-keys.py
endif
ifeq ($(CONFIG_MODULES),y)
initramfs-deps += $(module-binaries) $(module-aliases) $(module-symbols)
endif
test-programs := ktests mkfs-format-selftest confd-test confctl display-refresh-test ff-focus-buttons ff-task-back
test-programs += gui-anr-ui-selftest gui-app-host-selftest gui-app-bar-selftest
test-programs += apphost-selftest app-selftest
test-programs += gui-motion-timeline desktop-motion-panel
test-programs += ipcbus-death-selftest
ifeq ($(CONFIG_SELFTEST),y)
test-programs += vmmgrd-owner-selftest
ifeq ($(ARCH),arm64)
test-programs += vmmgrd-runtime-selftest
endif
endif
test-programs += auxmedia-gst-selftest
test-programs += desktop-shell-handheld-selftest
test-programs += fsbench
test-programs += ff-eink
test-programs += jobsched-selftest
test-programs += fastboot-selftest
test-programs += fastboot-tcploop
test-initramfs-deps += $(TOPDIR)/tests/fastboot/install.conf
test-programs += backup-selftest
test-programs += console-scrollback-input
test-programs += window-ime-target-selftest
test-programs += activity-lifecycle-selftest
test-programs += activity-compat-selftest
test-programs += watch-ambient-shell-selftest
test-programs += bootmgrd-startup-test bootmgrd-efi-error-test bootmgrd-shutdown-test
test-programs += uefi-shell-selftest
test-programs += bootmgrd-firmware-test
test-programs += image-selftest
test-programs += auxfs-catalog-selftest auxfs-files-selftest
test-programs += auxfs-transport-selftest auxfs-fuse-selftest auxfs-mount-proxy-selftest
test-programs += auxfs-provider-selftest
test-programs += partmgr-selftest
test-programs += gpt-shrink-selftest
test-programs += libinstall-selftest
test-programs += install-signing-selftest
test-programs += auxinstall-selftest
test-programs += auxfs-floor-selftest
test-programs += bootctrl-selftest
test-programs += auxslot-selftest
test-programs += android-images-selftest
test-programs += libinstall-writer-selftest
test-programs += android-images-fixtures-test
test-programs += audiod-selftest
test-programs += media-session-selftest
test-programs += vmctl-selftest
test-applets := apphost-input app-dialog-selftest app-launcher-selftest assistive-selftest \
	abootimg-selftest acpi-selftest adb-peer-test boot-linux-selftest ramdisk-create-selftest \
	clipboard-selftest pointer-test-selftest \
	emulated-input-selftest \
	ff-provider-display ff-provider-topology ff-provider-policy \
	ff-provider-input ff-provider-reservation ff-lifetime-close ff-service-idle-race \
	bcdedit-compat-selftest bcdedit-selftest bluetoothd-backend-selftest \
	bluetoothd-secret-selftest bluetoothd-selftest boot-config-selftest \
	bootmenu-selftest \
	bootmgrd-selftest busctl-scale-selftest calculator-selftest \
	calendar-selftest compress-test confd-selftest confmgr-drop \
	confmgr-selftest crypto-test desktop-session-selftest \
	alarmd-selftest \
	desktop-shell-battery-selftest desktop-shell-mobile-history-selftest \
	desktop-shell-network-selftest desktop-shell-app-principal-selftest \
	desktop-shell-notification-selftest \
	desktop-shell-production-accessibility-selftest desktop-shell-selftest \
	desktop-shell-task-preview-selftest desktop-shell-wallpaper-selftest \
	desktop-shell-taskbar-selftest desktop-shell-backoff-selftest \
	devctl-selftest dlopen-selftest efi-bus-selftest esysmgr-config-selftest \
	file-manager-selftest \
	gfx2d-scene gui-accessibility-selftest \
	gui-activity-selftest gui-css-selftest gui-form-factor-selftest \
	gui-freetype-selftest \
	gui-gfx2d-bench gui-gfx2d-selftest gui-i18n-selftest \
	gui-cutout-selftest gui-image-animation-selftest \
	gui-lvgl-selftest gui-resource-qualifier-selftest \
	gui-rotation-selftest gui-shell-prefs-selftest gui-stylus-selftest \
	gui-watch-ambient-selftest \
	gui-simd-selftest gui-terminal-protocol-selftest \
	gui-window-client-selftest gui-window-configuration-selftest \
	gui-xml-selftest hive-parsing httpd-selftest \
	ff-tablet-split ff-tablet-float ff-tv \
	image-viewer-selftest imaged-selftest ipcbus-bench \
	ipcbus-stress kexec-test ktest kvm-linux-test kvm-test \
	libc-string-selftest libc-tz-selftest log-viewer-selftest \
	logd-selftest vmmgrd-selftest lvgl-benchmark mount-manager-selftest \
	storaged-selftest storaged-usb-test \
	notification-selftest pkgd-selftest pkgd-window-selftest \
	portal-overlay-test portal-selftest widget-activity-selftest widget-desktop-selftest \
	widget-activation-selftest regedit-selftest \
	registry-editor-selftest screen-test screen-test-selftest \
	settings-selftest sh-selftest sshd-session-test sve-selftest \
	wallpaperd-selftest \
	system-monitor-selftest tcp-mass-stress terminal-selftest trace-selftest \
	toolbox-rw-consent toolbox-bind \
	text-editor-selftest touch-test touch-test-benchmark \
	touch-test-selftest uefi-dxe-load-selftest wifi-test \
	window-manager-selftest window-manager-activation-selftest \
	window-latency xml-demo xml-demo-selftest
ifeq ($(CONFIG_FUSE_FS),y)
test-applets += fuse-api-test fuse-hello fuse-passthrough
endif
ifeq ($(CONFIG_SELFTEST),y)
test-programs += nettools-selftest netd-wifi-selftest iw-selftest netctl-wifi-selftest thermal-status-selftest
ifeq ($(CONFIG_USB_GADGET),y)
test-programs += mtpd-selftest
endif
endif
ifeq ($(ARCH),arm64)
	test-applets += virt-vmm
	test-programs += vm-host-selftest
	test-programs += arm64-state-stress
endif
test-units := $(filter-out $(addprefix $(TOPDIR)/user/esysmgr/units/,\
	$(addsuffix .yaml,$(kifs-units) $(kifs-test-units))),\
	$(wildcard $(TOPDIR)/user/esysmgr/units/*.yaml $(TOPDIR)/user/esysmgr/units/*.json))
test-units := $(filter-out $(wildcard $(TOPDIR)/user/esysmgr/units/test-provider-*.yaml) \
	$(TOPDIR)/user/esysmgr/units/test-reservation-conflict.yaml \
	$(TOPDIR)/user/esysmgr/units/test-module-commands.yaml,$(test-units))
test-initramfs-deps := $(addprefix $(O)/user/,$(addsuffix .stripped.elf,$(test-programs))) \
	$(O)/user/ktests.stripped.elf \
	$(TOPDIR)/utils/fixtures/desktop-app-scope.desktop \
	$(O)/kernel/tests/task/smbios-external.dtb \
	$(test-units) $(test-locales) \
	$(TOPDIR)/data/icons/lvgl-benchmark.svg
test-initramfs-deps += $(wildcard $(TOPDIR)/utils/fixtures/qcom-power/*.dts)
test-initramfs-deps += $(fdt-shape-dtbs)
test-initramfs-deps += $(TOPDIR)/user/libauxinstall/tests/chunks.aead
test-initramfs-deps += $(system-app-test-zips)
test-initramfs-deps += $(wildcard $(TOPDIR)/tests/extpkg/fixtures/*.zip)
test-initramfs-deps += $(wildcard $(TOPDIR)/tests/extpkg/fixtures/*.pem)
test-initramfs-deps += $(TOPDIR)/user/gui/fonts/aux_cjk_gb2312.ttf
test-initramfs-deps += $(TOPDIR)/tests/extpkg/apphost-lifecycle.sh
test-initramfs-deps += $(shell find $(TOPDIR)/tests/extpkg/fixtures/hello-world -type f 2>/dev/null)
test-initramfs-deps += $(wildcard $(TOPDIR)/tests/tzdata/Test/*)
test-initramfs-deps += $(O)/user/fsbench-init.stripped.elf
test-initramfs-deps += $(O)/user/apphost.stripped.elf
test-initramfs-deps += $(O)/user/confd-test.stripped.elf
test-initramfs-deps += $(O)/user/coro-selftest.stripped.elf
qcom-remoteproc-dir := $(O)/qcom-remoteproc-fixtures
QCOM_RPROC_DTS ?= $(if $(strip $(LINUX_SRC)),$(LINUX_SRC),/mnt/linux-mainline)
qcom-remoteproc-missing := $(shell if [ ! -s "$(qcom-remoteproc-dir)/fixtures.list" ]; then echo yes; \
	else while IFS= read -r name; do \
		source=$$(cat "$(qcom-remoteproc-dir)/$$name.source" 2>/dev/null); \
		if [ -z "$$source" ] || \
		   { [ -f "$$source" ] && [ ! -f "$(qcom-remoteproc-dir)/$$name.dtb" ]; } || \
		   { [ ! -f "$$source" ] && [ ! -f "$(qcom-remoteproc-dir)/$$name.skip" ]; }; \
		then echo yes; break; fi; \
	done < "$(qcom-remoteproc-dir)/fixtures.list"; fi)
-include $(wildcard $(qcom-remoteproc-dir)/*.d)
test-initramfs-deps += $(qcom-remoteproc-dir)/.stamp
script-test-sources := $(wildcard $(TOPDIR)/user/script/tests/*.js \
	$(TOPDIR)/user/script/tests/*.lua)
ifeq ($(CONFIG_SCRIPT_MICROPYTHON),y)
script-test-sources += $(wildcard $(TOPDIR)/user/script/tests/*.py)
endif
ifneq ($(tcc-target),)
script-test-sources += $(TOPDIR)/user/script/tests/common.c $(TOPDIR)/user/script/tests/allocation.c
test-initramfs-deps += $(O)/user/scriptd.stripped.elf
endif
test-initramfs-deps += $(script-test-sources)
test-initramfs-deps += $(TOPDIR)/utils/console-scrollback-gui-test.sh
android-fixture-scripts := $(addprefix $(TOPDIR)/user/android-images/tests/,boot-roundtrip.sh exercise.sh guest-fixtures.sh)
test-initramfs-deps += $(android-fixture-scripts)
toolbox-rw-consent-script := $(TOPDIR)/user/toolbox/tests/rw-consent.sh
test-initramfs-deps += $(toolbox-rw-consent-script)
test-initramfs-deps += $(TOPDIR)/user/toolbox/tests/bind.sh
test-initramfs-deps += $(TOPDIR)/user/fastbootd/tests/guest.sh
test-initramfs-deps += $(TOPDIR)/user/vm-host/tests/selftest.yaml
ifneq ($(filter arm64 x86_64,$(ARCH)),)
linux-static-tls := $(O)/tests/linux-static/tls-probe
test-initramfs-deps += $(linux-static-tls)
linux-static-sync-file := $(O)/tests/linux-static/sync-file-probe
linux-static-media-buffers := $(O)/tests/linux-static/media-buffers-probe
linux-static-aplay := $(O)/tests/linux-static/aplay
linux-static-arecord := $(O)/tests/linux-static/arecord
linux-static-amixer := $(O)/tests/linux-static/amixer
test-initramfs-deps += $(linux-static-aplay) $(linux-static-arecord) \
	$(linux-static-amixer)
endif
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
ifneq ($(strip $(TEST_BUSYBOX)),)
test-initramfs-deps += $(TEST_BUSYBOX)
endif
ifneq ($(strip $(TEST_CURL)),)
test-initramfs-deps += $(TEST_CURL)
endif

$(initramfs-options-stamp): .FORCE
	@mkdir -p $(@D)
	@printf '%s\n' '$(initramfs-options-value)' > $@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi

$(test-initramfs-options-stamp): .FORCE
	@mkdir -p $(@D)
	@printf '%s\n' '$(test-initramfs-options-value)' > $@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi

$(O)/initramfs.cpio: $(initramfs-deps) $(initramfs-adb-keys-deps) \
		$(initramfs-options-stamp) $(TOPDIR)/initramfs/Makefile \
		$(TOPDIR)/utils/build-kifs-userspace.py
$(O)/initramfs.cpio: $(kifs-manifest)
ifneq ($(strip $(ADB_KEYS)),)
	@python3 $(TOPDIR)/utils/validate-adb-keys.py "$(ADB_KEYS)"
endif
	@mkdir -p $(@D)
	@echo "  CPIO    $$(realpath --relative-to=$(O) $@)"
	@[ ! -d $(INITRAMFS_DIR) ]||chmod -R u+w $(INITRAMFS_DIR)
	@rm -rf $(INITRAMFS_DIR)
	@mkdir -p $(INITRAMFS_DIR)/usr/share/icons/auxiliaryos
	@mkdir -p $(INITRAMFS_DIR)/usr/share/auxiliaryos/apps $(INITRAMFS_DIR)/usr/share/locale
	@mkdir -p $(INITRAMFS_DIR)/usr/share/mime/packages
	@mkdir -p $(INITRAMFS_DIR)/usr/share/auxiliaryos/security
	@mkdir -p $(INITRAMFS_DIR)/usr/share/httpd/api $(INITRAMFS_DIR)/usr/share/httpd/www
ifeq ($(TEST_PROVIDERS),1)
	@mkdir -p $(INITRAMFS_DIR)/etc/esysmgr/units
	@: > $(INITRAMFS_DIR)/etc/esysmgr/units/test-reservation-conflict.yaml
endif
ifneq ($(strip $(ADB_KEYS)),)
	@mkdir -m 0700 -p "$(INITRAMFS_DIR)/etc/adb"
	@install -m 0600 "$(ADB_KEYS)" "$(INITRAMFS_DIR)/etc/adb/adb_keys"
endif
ifeq ($(TEST_FIXTURES),1)
	@cp $(O)/kernel/tests/task/smbios-external.dtb $(INITRAMFS_DIR)/smbios-test.dtb
endif
ifeq ($(CONFIG_KIFS_BUILTIN),y)
else
	@python3 $(TOPDIR)/utils/build-kifs-userspace.py \
		$(kifs-manifest) "$(INITRAMFS_DIR)/userspace"
endif
	@cp $(initramfs-icons) $(INITRAMFS_DIR)/usr/share/icons/auxiliaryos/
	@cp $(wildcard $(TOPDIR)/data/mime/packages/*.xml) $(INITRAMFS_DIR)/usr/share/mime/packages/
	@install -m 0444 $(TOPDIR)/data/security/permissions \
		$(INITRAMFS_DIR)/usr/share/auxiliaryos/security/permissions
	@install -m 0444 $(TOPDIR)/data/security/privapp-permissions \
		$(INITRAMFS_DIR)/usr/share/auxiliaryos/security/privapp-permissions
	@cp $(wildcard $(TOPDIR)/data/httpd/api/*) $(INITRAMFS_DIR)/usr/share/httpd/api/
	@cp $(wildcard $(TOPDIR)/data/httpd/www/*) $(INITRAMFS_DIR)/usr/share/httpd/www/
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
ifneq ($(strip $(initramfs-desktops)),)
	@cp $(initramfs-desktops) $(INITRAMFS_DIR)/usr/share/auxiliaryos/apps/
endif
	@(cd $(O)/locale && cp --parents $(patsubst $(O)/locale/%,%,$(initramfs-locales)) $(INITRAMFS_DIR)/usr/share/locale/)
ifeq ($(CONFIG_MODULES),y)
	@mkdir -p $(INITRAMFS_DIR)/usr/lib/modules
	@cp $(module-binaries) $(module-aliases) $(module-symbols) $(INITRAMFS_DIR)/usr/lib/modules/
endif
	@(cd $(INITRAMFS_DIR) && find . -mindepth 1 | sort | cpio --create --quiet --format=newc --owner=+0:+0) > $@
	@ls -l $@

ifeq ($(TEST_FIXTURES),1)
ifeq ($(ARCH),arm64)
test-initramfs-deps += $(O)/utils/efi-fixtures/device-path-probe.efi \
	$(O)/utils/efi-fixtures/globals.efi $(O)/utils/efi-fixtures/reset.efi \
	$(O)/utils/efi-fixtures/cold.efi $(O)/utils/efi-fixtures/shutdown.efi \
	$(O)/utils/efi-fixtures/reset-action.efi
endif
# Keep the immutable test inventory in sync with the test archive.
$(O)/test-initramfs.cpio: $(O)/kernel.kern
endif

$(O)/test-initramfs.cpio: $(O)/initramfs.cpio $(test-initramfs-deps) \
		$(test-initramfs-options-stamp) $(TOPDIR)/initramfs/Makefile
	@echo "  CPIO    $$(realpath --relative-to=$(O) $@)"
	@[ ! -d $(TEST_INITRAMFS_DIR) ]||chmod -R u+w $(TEST_INITRAMFS_DIR)
	@rm -rf $(TEST_INITRAMFS_DIR)
	@mkdir -p $(TEST_INITRAMFS_DIR)/usr/bin $(TEST_INITRAMFS_DIR)/usr/lib/esysmgr/units \
		$(TEST_INITRAMFS_DIR)/usr/lib/dlopen $(TEST_INITRAMFS_DIR)/.local/lib
	@mkdir -p $(TEST_INITRAMFS_DIR)/var/log
	@: > $(TEST_INITRAMFS_DIR)/var/log/initramfs-marker
	@mkdir -p $(TEST_INITRAMFS_DIR)/etc/fastboot
	@cp $(TOPDIR)/tests/fastboot/install.conf $(TEST_INITRAMFS_DIR)/etc/fastboot/install.conf
	@mkdir -p $(TEST_INITRAMFS_DIR)/etc/fastboot
	@cp $(TOPDIR)/tests/fastboot/install.conf $(TEST_INITRAMFS_DIR)/etc/fastboot/install.conf
	@mkdir -p $(TEST_INITRAMFS_DIR)/tests/extpkg/fixtures
	@cp $(TOPDIR)/tests/extpkg/apphost-lifecycle.sh $(TEST_INITRAMFS_DIR)/tests/extpkg/
	@cp -r $(TOPDIR)/tests/extpkg/fixtures/hello-world $(TEST_INITRAMFS_DIR)/tests/extpkg/fixtures/
	@mkdir -p $(TEST_INITRAMFS_DIR)/tests/tzdata/Test
	@mkdir -p $(TEST_INITRAMFS_DIR)/tests/qcom-remoteproc
	@cp $(filter-out $(system-app-test-zips),$(filter %.zip %.pem,$(test-initramfs-deps))) \
		$(TEST_INITRAMFS_DIR)/tests/extpkg/fixtures/
	@mkdir -p $(TEST_INITRAMFS_DIR)/usr/share/app-tests
	@cp $(system-app-test-zips) $(TEST_INITRAMFS_DIR)/usr/share/app-tests/
	@cp $(filter $(TOPDIR)/tests/tzdata/%,$(test-initramfs-deps)) \
		$(TEST_INITRAMFS_DIR)/tests/tzdata/Test/
	@mkdir -p $(TEST_INITRAMFS_DIR)/qcom-power
	@mkdir -p $(TEST_INITRAMFS_DIR)/fdt-shape
	@cp $(fdt-shape-dtbs) $(TEST_INITRAMFS_DIR)/fdt-shape/
	@for source in $(filter %.dts,$(test-initramfs-deps));do \
		name=$$(basename $$source .dts); \
		dtc -I dts -O dtb -o $(TEST_INITRAMFS_DIR)/qcom-power/$$name.dtb $$source || exit; \
	done
	@for fixture in $(O)/qcom-remoteproc-fixtures/*.dtb $(O)/qcom-remoteproc-fixtures/*.skip; do \
		[ ! -f "$$fixture" ] || cp "$$fixture" $(TEST_INITRAMFS_DIR)/tests/qcom-remoteproc/ || exit 1; \
	done
	@cp $(O)/qcom-remoteproc-fixtures/fixtures.list $(TEST_INITRAMFS_DIR)/tests/qcom-remoteproc/
	@cp -r $(INITRAMFS_DIR)/. $(TEST_INITRAMFS_DIR)/
	@cp $(TOPDIR)/utils/fixtures/desktop-app-scope.desktop \
		$(TEST_INITRAMFS_DIR)/usr/share/auxiliaryos/apps/
ifeq ($(TEST_PROVIDERS),1)
	@mkdir -p $(TEST_INITRAMFS_DIR)/etc/esysmgr/units
	@for unit in test-provider-display test-provider-topology \
		test-provider-policy test-provider-input;do \
		ln -sfn /kifs/etc/esysmgr/units/$$unit.yaml \
			$(TEST_INITRAMFS_DIR)/etc/esysmgr/units/$$unit.yaml; \
	done
endif
ifeq ($(TEST_FIXTURES):$(ARCH),1:arm64)
	@mkdir -p $(TEST_INITRAMFS_DIR)/efi
	@cp $(O)/utils/efi-fixtures/device-path-probe.efi \
		$(O)/utils/efi-fixtures/globals.efi $(O)/utils/efi-fixtures/reset.efi \
		$(O)/utils/efi-fixtures/cold.efi $(O)/utils/efi-fixtures/shutdown.efi \
		$(O)/utils/efi-fixtures/reset-action.efi \
		$(TEST_INITRAMFS_DIR)/efi/
	@chmod 0755 $(TEST_INITRAMFS_DIR)/efi/device-path-probe.efi \
		$(TEST_INITRAMFS_DIR)/efi/globals.efi $(TEST_INITRAMFS_DIR)/efi/reset.efi \
		$(TEST_INITRAMFS_DIR)/efi/cold.efi $(TEST_INITRAMFS_DIR)/efi/shutdown.efi \
		$(TEST_INITRAMFS_DIR)/efi/reset-action.efi
endif
ifneq ($(strip $(ADB_KEYS)),)
	@chmod 0700 "$(TEST_INITRAMFS_DIR)/etc/adb"
	@chmod 0600 "$(TEST_INITRAMFS_DIR)/etc/adb/adb_keys"
endif
	@cp $(O)/kernel/tests/task/smbios-external.dtb $(TEST_INITRAMFS_DIR)/smbios-test.dtb
	@cp $(TOPDIR)/user/libauxinstall/tests/chunks.aead $(TEST_INITRAMFS_DIR)/auxinstall-chunks.aead
	@for app in $(test-programs);do cp $(O)/user/$$app.stripped.elf $(TEST_INITRAMFS_DIR)/usr/bin/$$app;done
	@for type in warm cold;do ln -sfn bootmgrd-shutdown-test $(TEST_INITRAMFS_DIR)/usr/bin/bootmgrd-$$type-test;done
	@cp $(O)/user/coro-selftest.stripped.elf $(TEST_INITRAMFS_DIR)/usr/bin/coro-selftest-child
	@cp $(O)/user/fsbench-init.stripped.elf $(TEST_INITRAMFS_DIR)/usr/bin/fsbench-init
	@cp $(TOPDIR)/utils/console-scrollback-gui-test.sh \
		$(TEST_INITRAMFS_DIR)/usr/bin/console-scrollback-gui-test
	@mkdir -p $(TEST_INITRAMFS_DIR)/tests/android-images
	@cp $(android-fixture-scripts) $(TEST_INITRAMFS_DIR)/tests/android-images/
	@cp $(TOPDIR)/user/fastbootd/tests/guest.sh $(TEST_INITRAMFS_DIR)/tests/android-images/fastbootd.sh
	@mkdir -p $(TEST_INITRAMFS_DIR)/tests/toolbox
	@cp $(toolbox-rw-consent-script) $(TEST_INITRAMFS_DIR)/tests/toolbox/rw-consent.sh
	@cp $(TOPDIR)/user/toolbox/tests/bind.sh $(TEST_INITRAMFS_DIR)/tests/toolbox/bind.sh
	@chmod 0755 $(TEST_INITRAMFS_DIR)/tests/toolbox/rw-consent.sh $(TEST_INITRAMFS_DIR)/tests/toolbox/bind.sh
	@chmod 0755 $(TEST_INITRAMFS_DIR)/usr/bin/console-scrollback-gui-test
ifneq ($(linux-static-tls),)
	@cp $(linux-static-tls) $(TEST_INITRAMFS_DIR)/usr/bin/linux-static-tls
	@cp $(linux-static-aplay) $(TEST_INITRAMFS_DIR)/usr/bin/linux-static-aplay
	@cp $(linux-static-arecord) $(TEST_INITRAMFS_DIR)/usr/bin/linux-static-arecord
	@cp $(linux-static-amixer) $(TEST_INITRAMFS_DIR)/usr/bin/linux-static-amixer
endif
	@for app in $(test-applets);do ln -sfn ktests $(TEST_INITRAMFS_DIR)/usr/bin/$$app;done
	@for app in ktest xml-demo;do ln -sfn ktests $(TEST_INITRAMFS_DIR)/usr/bin/$$app;done
	@ln -sfn ktests $(TEST_INITRAMFS_DIR)/usr/bin/tombstone-test
	@ln -sfn ktests $(TEST_INITRAMFS_DIR)/usr/bin/tombstone-rate-test
	@cp $(O)/user/apphost.stripped.elf $(TEST_INITRAMFS_DIR)/usr/bin/apphost
	@cp $(O)/user/scriptd.stripped.elf $(TEST_INITRAMFS_DIR)/usr/bin/scriptd
	@for app in script script-check script-selftest script-ownership;do ln -sfn scriptd $(TEST_INITRAMFS_DIR)/usr/bin/$$app;done
	@cp $(test-units) $(TEST_INITRAMFS_DIR)/usr/lib/esysmgr/units/
	@cp $(TOPDIR)/user/vm-host/tests/selftest.yaml \
		$(TEST_INITRAMFS_DIR)/usr/lib/esysmgr/units/selftest.yaml
	@cp $(O)/user/libdlopen-plugin.so $(O)/user/libdlopen-tls.so $(TEST_INITRAMFS_DIR)/usr/lib/
	@cp $(O)/user/libdlopen-bad.so $(TEST_INITRAMFS_DIR)/usr/lib/
	@cp $(addprefix $(O)/user/,$(dlopen-support-plugins)) \
		$(TEST_INITRAMFS_DIR)/usr/lib/dlopen/
	@cp $(O)/user/libdlopen-user.so $(TEST_INITRAMFS_DIR)/.local/lib/
ifneq ($(strip $(TEST_BUSYBOX)),)
	@cp $(TEST_BUSYBOX) $(TEST_INITRAMFS_DIR)/usr/bin/busybox
	@chmod 0755 $(TEST_INITRAMFS_DIR)/usr/bin/busybox
endif
ifneq ($(strip $(TEST_CURL)),)
	@cp $(TEST_CURL) $(TEST_INITRAMFS_DIR)/usr/bin/curl
	@chmod 0755 $(TEST_INITRAMFS_DIR)/usr/bin/curl
endif
	@mkdir -p $(TEST_INITRAMFS_DIR)/usr/share/script-tests
	@cp $(script-test-sources) $(TEST_INITRAMFS_DIR)/usr/share/script-tests/
	@cp $(filter $(TOPDIR)/data/icons/%,$(test-initramfs-deps)) \
		$(TEST_INITRAMFS_DIR)/usr/share/icons/auxiliaryos/
	@mkdir -p $(TEST_INITRAMFS_DIR)/usr/share/fonts/auxiliaryos
	@cp $(TOPDIR)/user/gui/fonts/aux_cjk_gb2312.ttf \
		$(TEST_INITRAMFS_DIR)/usr/share/fonts/auxiliaryos/cjk-gb2312.ttf
	@(cd $(O)/locale && cp --parents $(patsubst $(O)/locale/%,%,$(test-locales)) $(TEST_INITRAMFS_DIR)/usr/share/locale/)
	@(cd $(TEST_INITRAMFS_DIR) && find . -mindepth 1 | sort | cpio --create --quiet --format=newc --owner=+0:+0) > $@
	@ls -l $@

$(O)/tests/linux-static/tls-probe: $(TOPDIR)/tests/linux-static/tls-probe.c \
		$(TOPDIR)/initramfs/Makefile $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CC) -O2 -g -static -o $@ $<

$(O)/tests/linux-static/sync-file-probe: $(TOPDIR)/tests/linux-static/sync-file-probe.c
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CC) -O2 -g -Wall -Wextra -Werror -static -o $@ $<

$(O)/tests/linux-static/media-buffers-probe: $(TOPDIR)/tests/linux-static/media-buffers-probe.c
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CC) -O2 -g -Wall -Wextra -Werror -static -o $@ $<

$(O)/tests/linux-static/aplay: $(TOPDIR)/tests/linux-static/aplay.c
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CC) -O2 -g -Wall -Wextra -Werror -static -o $@ $<

$(O)/tests/linux-static/arecord: $(TOPDIR)/tests/linux-static/arecord.c
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CC) -O2 -g -Wall -Wextra -Werror -static -o $@ $<

$(O)/tests/linux-static/amixer: $(TOPDIR)/tests/linux-static/amixer.c
	@mkdir -p $(@D)
	@echo "  CCLD    $$(realpath --relative-to=$(O) $@)"
	@$(CC) -O2 -g -Wall -Wextra -Werror -static -o $@ $<

ifneq ($(linux-static-sync-file),)
ifeq ($(TEST_FIXTURES),1)
sync-file-root := $(O)/sync-file-initramfs.dir
$(O)/test-sync-file-initramfs.cpio: $(O)/initramfs.cpio $(linux-static-sync-file) $(linux-static-media-buffers) $(TOPDIR)/initramfs/Makefile
	@echo "  CPIO    $$(realpath --relative-to=$(O) $@)"
	@mkdir -p $(sync-file-root)/usr/bin
	@install -m 0755 $(linux-static-sync-file) $(sync-file-root)/usr/bin/linux-static-sync-file
	@install -m 0755 $(linux-static-media-buffers) $(sync-file-root)/usr/bin/linux-static-media-buffers
	@cp $(O)/initramfs.cpio $@.new
	@(cd $(sync-file-root) && printf '%s\n' usr usr/bin usr/bin/linux-static-sync-file usr/bin/linux-static-media-buffers | cpio --create --quiet --format=newc) >> $@.new
	@mv $@.new $@
all: $(O)/test-sync-file-initramfs.cpio
endif
endif

$(O)/test-initramfs-concat.cpio: $(O)/test-initramfs.cpio \
		$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/one.cpio \
		$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/two.cpio.gz \
		$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/one.cpio.legacy.lz4 \
		$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/one.cpio.zst \
		$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/two.cpio.xz \
		$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/two.cpio.lzma \
		$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/one.cpio.bz2 \
		$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/two.cpio.lz4 \
		$(TOPDIR)/utils/build-concat-initramfs.py
	@echo "  CONCAT  $$(realpath --relative-to=$(O) $@)"
	@python3 $(TOPDIR)/utils/build-concat-initramfs.py $@ $< \
		$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors
	@ls -l $@

$(qcom-remoteproc-dir)/.stamp: $(TOPDIR)/utils/qcom-remoteproc-fixtures.sh $(initramfs-options-stamp) $(if $(qcom-remoteproc-missing),.FORCE)
	@mkdir -p $(@D)
	@LINUX_SRC="$(LINUX_SRC)" $(TOPDIR)/utils/qcom-remoteproc-fixtures.sh $(@D) "$(QCOM_RPROC_DTS)"
	@touch $@

initramfs: $(O)/initramfs.cpio
test-initramfs.cpio: $(O)/test-initramfs.cpio
test-initramfs-concat.cpio: $(O)/test-initramfs-concat.cpio
.PHONY: initramfs test-initramfs.cpio test-initramfs-concat.cpio

target += $(O)/initramfs.cpio

ifeq ($(MAC_POLICY_TEST_KEY),1)
mac-test-dir := $(O)/test-mac-initramfs.dir
mac-test-files := $(addprefix $(O)/security/,$(filter-out test-policy.pub,$(mac-fixtures)))
$(O)/test-mac-initramfs.cpio: $(mac-test-files) $(mac-options-stamp) \
		$(kifs-userspace-deps) $(O)/user/libdlopen-user.so \
		$(O)/user/mac-exec-probe.stripped.elf $(TOPDIR)/initramfs/Makefile
	@echo "  CPIO    $$(realpath --relative-to=$(O) $@)"
	@[ ! -d $(mac-test-dir) ]||chmod -R u+w $(mac-test-dir)
	@rm -rf $(mac-test-dir)
	@mkdir -p $(mac-test-dir)/tmp/mac-fixtures
	@chmod 1777 $(mac-test-dir)/tmp
	@chmod 1777 $(mac-test-dir)/tmp
ifneq ($(CONFIG_KIFS_BUILTIN),y)
	@python3 $(TOPDIR)/utils/build-kifs-userspace.py \
		$(kifs-manifest) "$(mac-test-dir)/userspace"
endif
	@install -m 0444 $(mac-test-files) $(mac-test-dir)/tmp/mac-fixtures/
	@install -m 0755 $(O)/user/mac-exec-probe.stripped.elf $(mac-test-dir)/tmp/mac-fixtures/exec-probe
	@mkdir -p $(mac-test-dir)/tmp/mac-home/.local/lib
	@install -m 0444 $(O)/user/libdlopen-user.so $(mac-test-dir)/tmp/mac-home/.local/lib/
	@(cd $(mac-test-dir) && find . -mindepth 1 | sort | cpio --create --quiet --format=newc) > $@
all: $(O)/test-mac-initramfs.cpio
endif
