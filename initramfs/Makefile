# Build the initramfs the kernel boots from.
#
# The archive is plain ASCII cpio (newc), the same format Linux uses, so it
# can also be inspected with `cpio -itv < initramfs.cpio` on the host.

INITRAMFS_DIR := $(O)/initramfs.dir
ifeq ($(ARCH),arm64)
initramfs-kexec-deps := $(O)/user/kexec-test.stripped.elf
initramfs-kexec-deps += $(O)/user/kvm-test.stripped.elf
endif
initramfs-deps := \
	$(initramfs-kexec-deps) \
	$(O)/user/efi.stripped.elf \
	$(O)/user/esysmgr.stripped.elf \
	$(O)/user/esysctl.stripped.elf \
	$(O)/user/busctl.stripped.elf \
	$(O)/user/libyaml.stripped.so \
	$(O)/user/libcjson.stripped.so \
	$(wildcard $(TOPDIR)/user/esysmgr/units/*.yaml $(TOPDIR)/user/esysmgr/units/*.json) \
	$(O)/user/ktest.stripped.elf \
	$(O)/user/ktools.stripped.elf \
	$(O)/user/perf.stripped.elf \
	$(O)/user/nettools.stripped.elf \
	$(O)/user/iperf3.stripped.elf \
	$(O)/user/tcp-mass-stress.stripped.elf \
	$(O)/user/ipcbus-bench.stripped.elf \
	$(O)/user/ipcbus-stress.stripped.elf \
	$(O)/user/open.stripped.elf \
	$(O)/user/calculator.stripped.elf \
	$(O)/user/calendar.stripped.elf \
	$(O)/user/log-viewer.stripped.elf \
	$(O)/user/touch-test.stripped.elf \
	$(O)/user/screen-test.stripped.elf \
	$(O)/user/file-manager.stripped.elf \
	$(O)/user/text-editor.stripped.elf \
	$(O)/user/image-viewer.stripped.elf \
	$(O)/user/desktop-shell.stripped.elf \
	$(O)/user/window-manager.stripped.elf \
	$(O)/user/screenshot.stripped.elf \
	$(O)/user/desktop-session.stripped.elf \
	$(O)/user/notificationd.stripped.elf \
	$(O)/user/notify-send.stripped.elf \
	$(O)/user/imaged.stripped.elf \
	$(O)/user/assistive.stripped.elf \
	$(O)/user/terminal.stripped.elf \
	$(O)/user/settings.stripped.elf \
	$(O)/user/bootmenu.stripped.elf \
	$(O)/user/bootmgrd.stripped.elf \
	$(O)/user/system-monitor.stripped.elf \
	$(O)/user/sh.stripped.elf \
	$(O)/user/toolbox.stripped.elf \
	$(O)/user/ldso.stripped.elf \
	$(O)/user/libc.stripped.so \
	$(O)/user/liblvgl.stripped.so \
	$(O)/user/libgui.stripped.so \
	$(O)/user/libmxml.stripped.so \
	$(O)/user/libtsm.stripped.so \
	$(TOPDIR)/libs/mbedtls/cacert.pem \
	$(wildcard $(TOPDIR)/data/icons/*.svg) \
	$(wildcard $(TOPDIR)/user/*/*.xml) \
	$(user-mo-files)

$(O)/initramfs.cpio: $(initramfs-deps) $(TOPDIR)/initramfs/Makefile
	@mkdir -p $$(dirname $@)
	@echo "  CPIO    $$(realpath --relative-to=$(O) $@)"
	@rm -rf $(INITRAMFS_DIR)
	@mkdir -p $(INITRAMFS_DIR)/etc
	@mkdir -p $(INITRAMFS_DIR)/etc/ssl/certs
	@mkdir -p $(INITRAMFS_DIR)/dev
	@mkdir -p $(INITRAMFS_DIR)/sys
	@mkdir -p $(INITRAMFS_DIR)/tmp
	@# Every program in /usr/bin and every library in /usr/lib; the old places lead there.
	@mkdir -p $(INITRAMFS_DIR)/usr/bin $(INITRAMFS_DIR)/usr/lib
	@ln -s usr/bin $(INITRAMFS_DIR)/bin
	@ln -s usr/bin $(INITRAMFS_DIR)/sbin
	@ln -s bin $(INITRAMFS_DIR)/usr/sbin
	@ln -s usr/lib $(INITRAMFS_DIR)/lib
	@mkdir -p $(INITRAMFS_DIR)/usr/share/icons/auxiliaryos
	@cp $(O)/user/esysmgr.stripped.elf $(INITRAMFS_DIR)/usr/bin/esysmgr
	@cp $(O)/user/esysctl.stripped.elf $(INITRAMFS_DIR)/usr/bin/esysctl
	@cp $(O)/user/busctl.stripped.elf $(INITRAMFS_DIR)/usr/bin/busctl
	@mkdir -p $(INITRAMFS_DIR)/usr/lib/esysmgr/units $(INITRAMFS_DIR)/etc/esysmgr/units
	@cp $(TOPDIR)/user/esysmgr/units/*.yaml $(TOPDIR)/user/esysmgr/units/*.json $(INITRAMFS_DIR)/usr/lib/esysmgr/units/
	@cp $(O)/user/ktest.stripped.elf $(INITRAMFS_DIR)/usr/bin/ktest
	@cp $(O)/user/efi.stripped.elf $(INITRAMFS_DIR)/usr/bin/efi
	@cp $(O)/user/ktools.stripped.elf $(INITRAMFS_DIR)/usr/bin/ktools
	@if [ "$(ARCH)" = arm64 ];then cp $(O)/user/kexec-test.stripped.elf $(INITRAMFS_DIR)/usr/bin/kexec-test;fi
	@if [ "$(ARCH)" = arm64 ];then cp $(O)/user/kvm-test.stripped.elf $(INITRAMFS_DIR)/usr/bin/kvm-test;fi
	@cp $(O)/user/perf.stripped.elf $(INITRAMFS_DIR)/usr/bin/perf
	@cp $(O)/user/nettools.stripped.elf $(INITRAMFS_DIR)/usr/bin/nettools
	@cp $(O)/user/iperf3.stripped.elf $(INITRAMFS_DIR)/usr/bin/iperf3
	@cp $(O)/user/tcp-mass-stress.stripped.elf $(INITRAMFS_DIR)/usr/bin/tcp-mass-stress
	@cp $(O)/user/ipcbus-bench.stripped.elf $(INITRAMFS_DIR)/usr/bin/ipcbus-bench
	@cp $(O)/user/ipcbus-stress.stripped.elf $(INITRAMFS_DIR)/usr/bin/ipcbus-stress
	@cp $(O)/user/open.stripped.elf $(INITRAMFS_DIR)/usr/bin/open
	@cp $(O)/user/calculator.stripped.elf $(INITRAMFS_DIR)/usr/bin/calculator
	@cp $(O)/user/calendar.stripped.elf $(INITRAMFS_DIR)/usr/bin/calendar
	@cp $(O)/user/log-viewer.stripped.elf $(INITRAMFS_DIR)/usr/bin/log-viewer
	@cp $(O)/user/touch-test.stripped.elf $(INITRAMFS_DIR)/usr/bin/touch-test
	@cp $(O)/user/screen-test.stripped.elf $(INITRAMFS_DIR)/usr/bin/screen-test
	@cp $(O)/user/file-manager.stripped.elf $(INITRAMFS_DIR)/usr/bin/file-manager
	@cp $(O)/user/text-editor.stripped.elf $(INITRAMFS_DIR)/usr/bin/text-editor
	@cp $(O)/user/image-viewer.stripped.elf $(INITRAMFS_DIR)/usr/bin/image-viewer
	@cp $(O)/user/desktop-shell.stripped.elf $(INITRAMFS_DIR)/usr/bin/desktop-shell
	@cp $(O)/user/window-manager.stripped.elf $(INITRAMFS_DIR)/usr/bin/window-manager
	@cp $(O)/user/screenshot.stripped.elf $(INITRAMFS_DIR)/usr/bin/screenshot
	@cp $(O)/user/desktop-session.stripped.elf $(INITRAMFS_DIR)/usr/bin/desktop-session
	@cp $(O)/user/notificationd.stripped.elf $(INITRAMFS_DIR)/usr/bin/notificationd
	@cp $(O)/user/notify-send.stripped.elf $(INITRAMFS_DIR)/usr/bin/notify-send
	@cp $(O)/user/imaged.stripped.elf $(INITRAMFS_DIR)/usr/bin/imaged
	@cp $(O)/user/bootmgrd.stripped.elf $(INITRAMFS_DIR)/usr/bin/bootmgrd
	@cp $(O)/user/assistive.stripped.elf $(INITRAMFS_DIR)/usr/bin/assistive
	@cp $(O)/user/terminal.stripped.elf $(INITRAMFS_DIR)/usr/bin/terminal
	@cp $(O)/user/settings.stripped.elf $(INITRAMFS_DIR)/usr/bin/settings
	@cp $(O)/user/bootmenu.stripped.elf $(INITRAMFS_DIR)/usr/bin/bootmenu
	@cp $(O)/user/system-monitor.stripped.elf $(INITRAMFS_DIR)/usr/bin/system-monitor
	@cp $(TOPDIR)/libs/mbedtls/cacert.pem \
		$(INITRAMFS_DIR)/etc/ssl/certs/ca-certificates.crt
	@cp $(TOPDIR)/data/icons/*.svg $(INITRAMFS_DIR)/usr/share/icons/auxiliaryos/
	@mkdir -p $(INITRAMFS_DIR)/usr/share/auxiliaryos/apps
	@cp $(TOPDIR)/user/*/*.xml $(INITRAMFS_DIR)/usr/share/auxiliaryos/apps/
	@mkdir -p $(INITRAMFS_DIR)/usr/share/locale
	@cp -r $(O)/locale/. $(INITRAMFS_DIR)/usr/share/locale/
	@for app in arp arping ftpget ftpput ifconfig ip nc netcat netstat nslookup ntpd ping pscan route telnet telnetd tftp wget whois;do \
		ln -s nettools $(INITRAMFS_DIR)/usr/bin/$$app; \
	done
	@for app in eeprog flash_erase flash_eraseall flashcp gpio-event-mon gpio-hammer gpio-watch gpiodetect gpioget gpioinfo \
		gpiomon gpionotify gpioset hexdump i2cdetect i2cdump i2cget i2cset i2ctransfer kexec losetup lsblk lsgpio lsmtd lspci lsscsi \
		lsusb mmio mtd_debug mtdinfo mtdpart pcilmr setpci usb-devices usbhid-dump usbreset;do \
		ln -s ktools $(INITRAMFS_DIR)/usr/bin/$$app; \
	done
	@cp $(O)/user/sh.stripped.elf $(INITRAMFS_DIR)/usr/bin/sh
	@cp $(O)/user/toolbox.stripped.elf $(INITRAMFS_DIR)/usr/bin/toolbox
	@for app in arch base32 base64 basename bits cal cat chgrp chmod chown cksum clear cmp colrm column comm cp crc32 cut date dd df dir dirname dmesg du echo env expand factor false fio fold free getfacl getopt grep groups halt head hostid hostname id join kill killall less ln login logname logger look ls lscpu mcookie mkdir mktemp mknod more mount mountpoint mv namei nl nohup nologin nproc paste pathchk pgrep pidof pkill poweroff printf printenv prtstat ps pstree pwd readlink realpath reboot rename rev rm rmdir seq setfacl setsid shutdown sleep sort split stat strings sum sync tac tail tee test '[' timeout touch tr truncate true tsort tty umount uname unexpand uniq unlink uptime usleep uuidgen uuidparse vdir waitpid wc whereis which whoami yes;do \
		ln -s toolbox $(INITRAMFS_DIR)/usr/bin/$$app; \
	done
	@ln -s toolbox $(INITRAMFS_DIR)/usr/bin/getty
	@cp $(O)/user/ldso.stripped.elf $(INITRAMFS_DIR)/usr/lib/ld.so
	@cp $(O)/user/libc.stripped.so $(INITRAMFS_DIR)/usr/lib/libc.so
	@cp $(O)/user/liblvgl.stripped.so $(INITRAMFS_DIR)/usr/lib/liblvgl.so
	@cp $(O)/user/libgui.stripped.so $(INITRAMFS_DIR)/usr/lib/libgui.so
	@cp $(O)/user/libmxml.stripped.so $(INITRAMFS_DIR)/usr/lib/libmxml.so
	@cp $(O)/user/libtsm.stripped.so $(INITRAMFS_DIR)/usr/lib/libtsm.so
	@cp $(O)/user/libyaml.stripped.so $(INITRAMFS_DIR)/usr/lib/libyaml.so
	@cp $(O)/user/libcjson.stripped.so $(INITRAMFS_DIR)/usr/lib/libcjson.so
	@printf 'Welcome to AuxiliaryOS\n' > $(INITRAMFS_DIR)/etc/motd
	@ln -s motd $(INITRAMFS_DIR)/etc/motd.link
	@printf 'root::0:0:root:/:/bin/sh\n' > $(INITRAMFS_DIR)/etc/passwd
	@printf 'root:x:0:\n' > $(INITRAMFS_DIR)/etc/group
	@printf '\\s \\r (\\n)\n\n' > $(INITRAMFS_DIR)/etc/issue
	@printf 'PATH=/usr/bin\nHOME=/\nTERM=linux\n' > $(INITRAMFS_DIR)/etc/profile
	@(cd $(INITRAMFS_DIR) && \
		find . -mindepth 1 | sort | \
		cpio --create --quiet --format=newc) > $@
	@ls -l $@

initramfs: $(O)/initramfs.cpio
.PHONY: initramfs

target += $(O)/initramfs.cpio
