kifs-programs := esysmgr busmgr confd logd pkgd bootd ktools nettools desktopd \
	calculator calendar log-viewer file-manager text-editor image-viewer \
	terminal settings confmgr bootmenu \
	system-monitor regedit registry-editor boot-config toolbox ktests \
	ldso scriptd confctl
ifeq ($(ARCH),arm64)
	kifs-programs += virt-vmm
endif
kifs-libraries := libc libconf libcompress libimage liblvgl libgui libmxml libtsm libyaml libcjson \
	libhivex libbcdedit libscript libguiscript
kifs-units := confd sshd logd syslog getty bootmgrd portald bluetoothd desktop-session netd app-registry
ifeq ($(CONFIG_FUSE_FS),y)
	kifs-libraries += libfuse3
endif
ifeq ($(CONFIG_MODULES),y)
kifs-units += modules
endif
$(O)/kernel/fs/kifs/builtin.S.o: \
	$(addprefix $(O)/user/,$(addsuffix .stripped.elf,$(kifs-programs))) \
	$(addprefix $(O)/user/,$(addsuffix .stripped.so,$(kifs-libraries))) \
	$(addprefix $(TOPDIR)/user/esysmgr/units/,$(addsuffix .yaml,$(kifs-units))) \
	$(TOPDIR)/libs/mbedtls/cacert.pem \
	$(TOPDIR)/user/confd/defaults/desktop.conf \
	$(TOPDIR)/user/confd/defaults/network.conf $(TOPDIR)/user/sshd/sshd.conf
target-flags-kernel-fs-kifs += -DOUTDIR=$(O) -DUNITDIR=$(TOPDIR)/user/esysmgr/units -DSRCDIR=$(TOPDIR)
target-kernel-fs-kifs += $(O)/kernel/fs/kifs/builtin.S.o
target-kernel-fs-kifs += $(O)/kernel/fs/kifs/kifs.c.o
$(O)/kernel/fs/kifs/builtin.a: $(target-kernel-fs-kifs)
target-kernel-fs += $(O)/kernel/fs/kifs/builtin.a
