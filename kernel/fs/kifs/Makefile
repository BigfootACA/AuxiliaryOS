kifs-programs := esysmgr esysctl busctl busmgr devctl usbstorage confd sshd logd logctl logcat smbiosctl efi ktools perf nettools iperf3 open \
	calculator calendar log-viewer file-manager text-editor image-viewer \
	desktop-shell window-manager screenshot desktop-session notificationd \
	notify-send portald imaged assistive terminal settings confmgr bootmenu bootmgrd btmgrd \
	system-monitor regedit bcdedit registry-editor boot-config sh toolbox \
	ldso script xml-demo app-registry
ifeq ($(ARCH),arm64)
kifs-programs += virt-vmm
endif
kifs-libraries := libc libconf libcompress libimage liblvgl libgui libmxml libtsm libyaml libcjson \
	libhivex libbcdedit libscript libguiscript
kifs-units := confd sshd logd syslog getty bootmgrd portald btmgrd desktop-session network-dhcp app-registry
ifeq ($(CONFIG_FUSE_FS),y)
kifs-programs += fusermount3 fuse-hello fuse-passthrough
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
	$(TOPDIR)/user/confd/defaults/desktop.conf $(TOPDIR)/user/sshd/sshd.conf
target-flags-kernel-fs-kifs += -DOUTDIR=$(O) -DUNITDIR=$(TOPDIR)/user/esysmgr/units -DSRCDIR=$(TOPDIR)
target-kernel-fs-kifs += $(O)/kernel/fs/kifs/builtin.S.o
target-kernel-fs-kifs += $(O)/kernel/fs/kifs/kifs.c.o
$(O)/kernel/fs/kifs/builtin.a: $(target-kernel-fs-kifs)
target-kernel-fs += $(O)/kernel/fs/kifs/builtin.a
