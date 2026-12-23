TEST_FIXTURES ?=
kifs-programs := adb-shell-guard esysmgr auxfs auxinstall busmgr confd logd pkgd apphost bootd ktools nettools desktopd alarmd \
	thermal-status \
	calculator calendar log-viewer file-manager text-editor image-viewer \
	terminal mount-manager storaged settings confmgr bootmenu \
	abootimg android-images fastbootd acpi boot-linux ramdisk-create uefi-dxe-load bootctrl clipboard pointer-test emulated-input \
	system-monitor regedit registry-editor boot-config toolbox partmgr \
	ldso scriptd confctl mediactl audiod media-sessiond vmmgrd deviced standbyd standbyctl usbd fastboot-installd powerd vhdmap
ifeq ($(ARCH),arm64)
kifs-programs += virt-vmm vmctl
endif
USERDATA_RESIZE ?=1
ifeq ($(USERDATA_RESIZE),1)
kifs-programs += userdata-resize
target-flags-kernel-fs-kifs += -DKIFS_USERDATA_RESIZE
endif
kifs-libraries := libc libcoro libconf libcompress libbackup libimage libauxmedia libauxmediasession libauxmedia-gst liblvgl libgui libmxml libmime libtsm libyaml libcjson \
	libnotification libhivex libbcdedit libinstall libinstall-signing libgpt libbootctrl libpartmgr libscript libguiscript libandroidimg libfastboot
kifs-units := confd auxos-meta auxinstall sshd logd syslog getty bootmgrd storaged pkgd portald desktop-tasks wallpaperd live-wallpaperd bluetoothd desktop-session desktop-session-log netd ntpd dropbox dropbox-storage-ready alarmd \
	dhcpd dnsd dnsd-socket modemd app-registry thermal-status httpd vmmgrd bootctrl mount-manager audiod media-sessiond standbyd usbd fastboot-installd deviced powerd vhdmap android-data
kifs-units += emulated-input emulated-keyboard
	kifs-units += file-chooser-activity input-activity message-activity
ifeq ($(CONFIG_USB_GADGET),y)
kifs-programs += mtpd
kifs-units += mtpd
endif
kifs-libraries += libext4 libmkfs
kifs-test-units := test-firmware-access test-battstats test-link-abi role-probe \
	test-role-service test-role-power test-role-usb test-role-device \
	test-role-admin test-role-userns \
	test-role-admin-drop test-role-untrusted test-role-pending-admin-drop \
	test-role-accessibility test-role-accessibility-other \
	test-role-service-egid test-role-accessibility-egid \
	test-role-pending-service-egid test-role-pending-accessibility-egid \
	test-role-missing-user test-usbd-caller \
	test-role-ipc-admin test-role-ipc-none test-role-ipc-ruid \
	test-role-ipc-euid test-role-ipc-nocap test-role-ipc-ptrace \
	test-role-ipc-fork \
	test-role-ipc-userns test-role-ipc-service test-role-ipc-service-fork \
	test-role-ipc-service-ids test-role-name-spoof \
	test-role-ipc-drop test-role-ipc-keep \
	test-role-grant-root test-role-grant-nogrant test-role-grant-groups \
	test-role-grant-user test-role-grant-dropped \
	test-role-priv-suid-user test-role-priv-drop-exec \
	test-role-priv-drop-suid test-role-priv-nnp test-role-priv-noroot \
	test-role-console-root test-role-console-user test-role-console-minus \
	test-getty-pty-root test-getty-pty-user test-getty-pty-minus \
	test-getty-login-root test-getty-login-user \
	test-whoami-service \
	apphost-input-test \
	test-client-death-two test-client-death \
	desktop-app-e2e \
	emulated-input-test \
	ktest-run desktop-session-test \
	handheld-shell-smoke-wm handheld-shell-smoke-desktop \
	handheld-shell-smoke-mobile handheld-shell-smoke-handheld \
	desktop-shell-input-session desktop-smoke-assistive \
	test-role-app-events test-role-no-app-events test-role-app-events-hold \
	test-service-idle test-service-idle-fail \
	test-lease-allowed test-lease-root-only test-lease-group test-lease-capability \
	test-lease-restart-dependent test-lease-restart-fallback test-lease-restart-native \
	test-lease-dependency test-lease-auto \
	test-lease-dependency-socket test-lease-stopping \
	test-lease-wait-blocker test-lease-waiting \
	test-lease-restart-error test-role-ipcbus-grant
kifs-test-programs := role-probe role-probe2 role-probe-other ktests android-images-selftest link-abi firmware-access
kifs-test-programs += emulated-input-selftest mkfs-format-selftest
ifeq ($(CONFIG_MODULE_SELFTEST),y)
kifs-test-programs += module-commands
kifs-test-units += test-module-commands
endif
ifeq ($(TEST_PROVIDERS),1)
kifs-programs += test-provider
kifs-units += test-provider-display test-provider-topology test-provider-policy test-provider-input
kifs-units += test-reservation-conflict
target-flags-kernel-fs-kifs += -DKIFS_TEST_PROVIDERS
endif
kifs-desktop-files := $(foreach program,$(filter-out $(system-apps-installed),$(kifs-programs)),\
	$(wildcard $(TOPDIR)/user/$(program)/$(program).desktop))
kifs-icon-files := $(filter-out $(TOPDIR)/data/icons/touch-test.svg \
	$(TOPDIR)/data/icons/screen-test.svg $(TOPDIR)/data/icons/lvgl-benchmark.svg,\
	$(wildcard $(TOPDIR)/data/icons/*.svg))
kifs-options-stamp := $(O)/.kifs-options
kifs-manifest := $(O)/kifs.manifest
kifs-fs-config := $(TOPDIR)/data/security/fs_config
$(kifs-options-stamp): .FORCE
	@mkdir -p $(@D)
	@printf '%s\n' 'ADB_KEYS=$(ADB_KEYS)' 'TEST_FIXTURES=$(TEST_FIXTURES)' \
		'TEST_PROVIDERS=$(TEST_PROVIDERS)' 'INSTALL_WIMLIB=$(INSTALL_WIMLIB)' > $@.new
	@printf '%s\n' 'XML_APPS=$(XML_APPS)' >> $@.new
	@printf '%s\n' 'MAC_POLICY_PUBLIC_KEY=$(MAC_POLICY_PUBLIC_KEY)' >> $@.new
	@printf '%s\n' 'MAC_POLICY_TEST_KEY=$(MAC_POLICY_TEST_KEY)' >> $@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi
ifneq ($(strip $(ADB_KEYS)),)
kifs-adb-keys := $(O)/kifs-adb-keys
$(kifs-adb-keys): $(ADB_KEYS) $(TOPDIR)/utils/validate-adb-keys.py $(kifs-options-stamp)
	@python3 $(TOPDIR)/utils/validate-adb-keys.py "$(ADB_KEYS)"
	@install -m 0600 "$(ADB_KEYS)" "$@"
target-flags-kernel-fs-kifs += -DKIFS_ADB_KEYS
endif
$(O)/kernel/fs/kifs/kifs.c.o $(O)/kernel/fs/kifs/builtin.S.o \
	$(O)/kernel/fs/kifs/kifs-source-builtin.c.o \
	$(O)/kernel/fs/kifs/kifs-source-cpio.c.o: $(kifs-options-stamp)
ifeq ($(CONFIG_FUSE_FS),y)
kifs-libraries += libfuse3
endif
kifs-user-files := \
	$(TOPDIR)/data/security/system-packages $(TOPDIR)/data/security/permissions \
	$(TOPDIR)/data/security/permission-groups $(TOPDIR)/data/security/privapp-permissions \
	$(O)/security/policy.bin \
	$(kifs-adb-keys) \
	$(kifs-desktop-files) $(kifs-icon-files) \
	$(addprefix $(O)/user/,$(addsuffix .stripped.elf,$(kifs-programs))) \
	$(addprefix $(O)/user/,$(addsuffix .stripped.so,$(kifs-libraries))) \
	$(addprefix $(TOPDIR)/user/esysmgr/units/,$(addsuffix .yaml,$(kifs-units))) \
	$(TOPDIR)/libs/mbedtls/cacert.pem \
	$(TOPDIR)/user/confd/defaults/android-data.yaml \
	$(TOPDIR)/user/confd/defaults/desktop.conf \
	$(TOPDIR)/user/confd/defaults/network.conf \
	$(TOPDIR)/user/confd/defaults/httpd.yaml $(TOPDIR)/user/sshd/sshd.conf \
	$(TOPDIR)/data/audio/policy.conf
ifeq ($(XML_APPS),1)
kifs-user-files += $(O)/system-packages $(system-app-zips)
target-flags-kernel-fs-kifs += -DKIFS_XML_APPS
endif
ifeq ($(INSTALL_WIMLIB),1)
ifneq ($(ARCH),arm64)
$(error INSTALL_WIMLIB=1 requires an arm64 image)
endif
wimlib-dist-files := wimlib-imagex wimlib-notice wimlib-GPLv3 wimlib-LGPLv3 \
	ntfs-3g-GPLv2 ntfs-3g-COPYING.LIB SOURCE-OFFER sources.urls sources.sha256 \
	wimlib_1.14.4.orig.tar.gz ntfs-3g_2022.10.3.orig.tar.gz
kifs-user-files += $(addprefix $(O)/wimlib-fixture/,$(wimlib-dist-files)) \
	$(TOPDIR)/utils/build-wimlib-fixture.sh
target-flags-kernel-fs-kifs += -DKIFS_INSTALL_WIMLIB
endif
ifeq ($(TEST_FIXTURES),1)
kifs-user-files += $(addprefix $(TOPDIR)/user/esysmgr/units/,$(addsuffix .yaml,$(kifs-test-units)))
kifs-user-files += $(addprefix $(O)/user/,$(addsuffix .stripped.elf,$(kifs-test-programs)))
kifs-user-files += $(O)/user/ktests.stripped.elf
kifs-user-files += $(wildcard $(TOPDIR)/tests/extpkg/fixtures/*.zip)
kifs-user-files += $(wildcard $(TOPDIR)/tests/extpkg/fixtures/*.pem)
kifs-user-files += $(O)/user/ktests.stripped.elf $(O)/kifs-usbd-test.yaml
$(O)/kifs-usbd-test.yaml: $(TOPDIR)/user/esysmgr/units/usbd.yaml $(TOPDIR)/user/esysmgr/tests/usbd-reload.yaml
	@mkdir -p $(@D)
	@cat $^ > $@
endif
$(O)/kernel/fs/kifs/builtin.S.o: $(TOPDIR)/kernel/fs/kifs/Makefile \
	$(if $(filter y,$(CONFIG_KIFS_BUILTIN)),$(kifs-user-files))
target-flags-kernel-fs-kifs += -DOUTDIR=$(O) -DUNITDIR=$(TOPDIR)/user/esysmgr/units -DSRCDIR=$(TOPDIR)
ifeq ($(TEST_FIXTURES),1)
target-flags-kernel-fs-kifs += -DKIFS_TEST_CONTENTS
target-flags-kernel-fs-kifs += -DKIFS_PKG_FIXTURES
endif
$(O)/include/generated/fs-config.h: $(kifs-manifest) $(kifs-fs-config) \
		$(TOPDIR)/utils/check-fs-config.py
	@python3 -B $(TOPDIR)/utils/check-fs-config.py $(kifs-fs-config) $(kifs-manifest) $@ \
		$(if $(strip $(ADB_KEYS)),,/etc/adb/adb_keys)
$(O)/.kifs-fs-config-check: $(O)/include/generated/fs-config.h
	@touch $@
$(O)/kernel/fs/kifs/builtin.S.o: $(O)/.kifs-fs-config-check
ifeq ($(CONFIG_KIFS_COMPRESS_ZSTD),y)
kifs-obj := $(O)/kernel/fs/kifs
-include $(kifs-obj)/builtin.S.d
$(kifs-obj)/index.o: $(kifs-obj)/builtin.S.o
	@$(OBJCOPY) --remove-section=.kifs.raw $< $@
$(kifs-obj)/payload.zst: $(kifs-obj)/builtin.S.o
	@$(OBJCOPY) -O binary --only-section=.kifs.raw $< $@.raw
	@zstd -q -f -T1 -12 --check --zstd=wlog=20 $@.raw -o $@.new
	@mv $@.new $@ && rm -f $@.raw
$(kifs-obj)/packed.S.o: $(kifs-obj)/payload.zst
target-kernel-fs-kifs += $(kifs-obj)/index.o $(kifs-obj)/packed.S.o
else
target-kernel-fs-kifs += $(O)/kernel/fs/kifs/builtin.S.o
endif
target-kernel-fs-kifs += $(O)/kernel/fs/kifs/kifs.c.o
target-kernel-fs-kifs += $(O)/kernel/fs/kifs/kifs-source-builtin.c.o
target-kernel-fs-kifs += $(O)/kernel/fs/kifs/kifs-source-cpio.c.o
$(O)/kernel/fs/kifs/builtin.a: $(target-kernel-fs-kifs)
target-kernel-fs += $(O)/kernel/fs/kifs/builtin.a

kifs-manifest-flags := -DKIFS_MANIFEST -DOUTDIR=$(O) \
	-DUNITDIR=$(TOPDIR)/user/esysmgr/units -DSRCDIR=$(TOPDIR)
ifneq ($(strip $(MAC_POLICY_PUBLIC_KEY)),)
$(O)/security/policy.pub: $(MAC_POLICY_PUBLIC_KEY)
	@mkdir -p $(@D)
	@test "$$(stat -c %s "$<")" = 32
	@install -m 0644 "$<" "$@"
kifs-user-files += $(O)/security/policy.pub
$(O)/kernel/fs/kifs/builtin.S.o: $(O)/security/policy.pub
target-flags-kernel-fs-kifs += -DKIFS_MAC_KEY
kifs-manifest-flags += -DKIFS_MAC_KEY
endif
ifneq ($(filter userdata-resize,$(kifs-programs)),)
kifs-manifest-flags += -DKIFS_USERDATA_RESIZE
endif
ifeq ($(XML_APPS),1)
kifs-manifest-flags += -DKIFS_XML_APPS
endif
ifeq ($(INSTALL_WIMLIB),1)
kifs-manifest-flags += -DKIFS_INSTALL_WIMLIB
endif
ifeq ($(TEST_PROVIDERS),1)
kifs-manifest-flags += -DKIFS_TEST_PROVIDERS
endif
ifeq ($(TEST_FIXTURES),1)
kifs-manifest-flags += -DKIFS_TEST_CONTENTS
kifs-manifest-flags += -DKIFS_PKG_FIXTURES
endif
ifneq ($(strip $(ADB_KEYS)),)
kifs-manifest-flags += -DKIFS_ADB_KEYS
endif
$(kifs-manifest): $(TOPDIR)/kernel/fs/kifs/contents.h \
		$(TOPDIR)/kernel/fs/kifs/contents-test.h \
		$(TOPDIR)/kernel/fs/kifs/kifs-manifest.h $(kifs-options-stamp) \
		$(TOPDIR)/kernel/fs/kifs/Makefile
	@mkdir -p $(@D)
	@echo "  CPP     $$(realpath --relative-to=$(O) $@)"
	@$(CPP) -P $(default-incs) $(default-ccflags) $(kifs-manifest-flags) \
		-x c -include $(TOPDIR)/kernel/fs/kifs/kifs-manifest.h \
		/dev/null -o $@

.PHONY: check-kifs-production
check-kifs-production: $(kifs-manifest)
	@python3 -B $(TOPDIR)/utils/check-kifs-production.py $(kifs-manifest)

ifeq ($(filter 1,$(TEST_FIXTURES) $(TEST_PROVIDERS)),)
$(O)/.kifs-production-check: $(kifs-manifest) $(TOPDIR)/utils/check-kifs-production.py
	@python3 -B $(TOPDIR)/utils/check-kifs-production.py $(kifs-manifest)
	@touch $@
$(O)/kernel/fs/kifs/builtin.S.o: $(O)/.kifs-production-check
endif

ifeq ($(CONFIG_KIFS_BUILTIN),y)
kifs-userspace-deps :=
else
kifs-userspace-deps := $(kifs-manifest) $(kifs-user-files)
endif
