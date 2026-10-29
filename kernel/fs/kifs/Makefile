kifs-programs := esysmgr busmgr confd logd pkgd bootd ktools nettools desktopd \
	calculator calendar log-viewer file-manager text-editor image-viewer \
	terminal settings confmgr bootmenu \
	system-monitor regedit registry-editor boot-config toolbox \
	ldso scriptd confctl
ifeq ($(ARCH),arm64)
	kifs-programs += virt-vmm
endif
kifs-libraries := libc libconf libcompress libimage liblvgl libgui libmxml libmime libtsm libyaml libcjson \
	libhivex libbcdedit libscript libguiscript
kifs-units := confd sshd logd syslog getty bootmgrd portald bluetoothd desktop-session netd app-registry httpd
kifs-options-stamp := $(O)/.kifs-options
$(kifs-options-stamp): .FORCE
	@mkdir -p $(@D)
	@printf '%s\n' 'ADB_KEYS=$(ADB_KEYS)' > $@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi
ifneq ($(strip $(ADB_KEYS)),)
kifs-adb-keys := $(O)/kifs-adb-keys
$(kifs-adb-keys): $(ADB_KEYS) $(TOPDIR)/utils/validate-adb-keys.py $(kifs-options-stamp)
	@python3 $(TOPDIR)/utils/validate-adb-keys.py "$(ADB_KEYS)"
	@install -m 0600 "$(ADB_KEYS)" "$@"
target-flags-kernel-fs-kifs += -DKIFS_ADB_KEYS
endif
$(O)/kernel/fs/kifs/kifs.c.o $(O)/kernel/fs/kifs/builtin.S.o: $(kifs-options-stamp)
ifeq ($(CONFIG_FUSE_FS),y)
kifs-libraries += libfuse3
endif
ifeq ($(CONFIG_MODULES),y)
kifs-units += modules
endif
$(O)/kernel/fs/kifs/builtin.S.o: \
	$(kifs-adb-keys) \
	$(addprefix $(O)/user/,$(addsuffix .stripped.elf,$(kifs-programs))) \
	$(addprefix $(O)/user/,$(addsuffix .stripped.so,$(kifs-libraries))) \
	$(addprefix $(TOPDIR)/user/esysmgr/units/,$(addsuffix .yaml,$(kifs-units))) \
	$(TOPDIR)/libs/mbedtls/cacert.pem \
	$(TOPDIR)/user/confd/defaults/desktop.conf \
	$(TOPDIR)/user/confd/defaults/network.conf \
	$(TOPDIR)/user/confd/defaults/httpd.yaml $(TOPDIR)/user/sshd/sshd.conf
target-flags-kernel-fs-kifs += -DOUTDIR=$(O) -DUNITDIR=$(TOPDIR)/user/esysmgr/units -DSRCDIR=$(TOPDIR)
target-kernel-fs-kifs += $(O)/kernel/fs/kifs/builtin.S.o
target-kernel-fs-kifs += $(O)/kernel/fs/kifs/kifs.c.o
$(O)/kernel/fs/kifs/builtin.a: $(target-kernel-fs-kifs)
target-kernel-fs += $(O)/kernel/fs/kifs/builtin.a
