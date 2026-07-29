# Build the initramfs the kernel boots from.
#
# The archive is plain ASCII cpio (newc), the same format Linux uses, so it
# can also be inspected with `cpio -itv < initramfs.cpio` on the host.

INITRAMFS_DIR := $(O)/initramfs.dir
initramfs-deps := $(O)/user/kinit.stripped.elf $(O)/user/libc.stripped.so

$(O)/initramfs.cpio: $(initramfs-deps) $(TOPDIR)/initramfs/Makefile
	@mkdir -p $$(dirname $@)
	@echo "  CPIO    $$(realpath --relative-to=$(O) $@)"
	@rm -rf $(INITRAMFS_DIR)
	@mkdir -p $(INITRAMFS_DIR)/lib
	@mkdir -p $(INITRAMFS_DIR)/etc
	@mkdir -p $(INITRAMFS_DIR)/dev
	@cp $(O)/user/kinit.stripped.elf $(INITRAMFS_DIR)/init
	@cp $(O)/user/libc.stripped.so $(INITRAMFS_DIR)/lib/libc.so
	@printf 'kernel initramfs\n' > $(INITRAMFS_DIR)/etc/motd
	@ln -s motd $(INITRAMFS_DIR)/etc/motd.link
	@printf 'root:x:0:0:root:/:/init\n' > $(INITRAMFS_DIR)/etc/passwd
	@(cd $(INITRAMFS_DIR) && \
		find . -mindepth 1 | sort | \
		cpio --create --quiet --format=newc) > $@
	@ls -l $@

initramfs: $(O)/initramfs.cpio
.PHONY: initramfs

target += $(O)/initramfs.cpio
