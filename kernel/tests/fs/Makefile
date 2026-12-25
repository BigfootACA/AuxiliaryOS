include $(TOPDIR)/kernel/tests/fs/fat-selftest/Makefile
include $(TOPDIR)/kernel/tests/fs/fs-core-selftest/Makefile
include $(TOPDIR)/kernel/tests/fs/optical-selftest/Makefile
target-kernel-tests-fs += $(O)/kernel/tests/fs/iov-iter-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/inode-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/dcache-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/dcache-race-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/node-index-selftest.c.o
target-kernel-tests-fs += $(if $(CONFIG_FUSE_FS),$(O)/kernel/tests/fs/fuse-dcache-selftest.c.o)
target-kernel-tests-fs += $(O)/kernel/tests/fs/read-write-iter-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fixtures/fs-iter-count.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fixtures/fs-release.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/filemap-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/ext-buffer-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/buffer-writeback-selftest.c.o
target-kernel-tests-fs += $(if $(CONFIG_F2FS_FS),$(O)/kernel/tests/fs/f2fs-readonly-selftest.c.o)
target-kernel-tests-fs += $(if $(CONFIG_F2FS_FS),$(O)/kernel/tests/fs/fiemap-selftest.c.o)
target-flags-kernel-tests-fs-fiemap-selftest.c.o += -Os
target-kernel-tests-fs += $(if $(CONFIG_F2FS_FS),$(O)/kernel/tests/fs/f2fs-relocate-selftest.c.o)
target-kernel-tests-fs += $(if $(CONFIG_F2FS_FS),$(O)/kernel/tests/fs/f2fs-shrink-selftest.c.o)
target-kernel-tests-fs += $(if $(CONFIG_F2FS_FS),$(O)/kernel/tests/fs/f2fs-namespace-selftest.c.o)
# These selftests are resident in the same constrained KVM image as the MM
# test; size optimization preserves their coverage while reducing allocator
# pressure during the OOM/reclaim checks.
target-flags-kernel-tests-fs-f2fs-readonly-selftest.c.o += -Os
target-flags-kernel-tests-fs-f2fs-relocate-selftest.c.o += -Os
target-flags-kernel-tests-fs-f2fs-shrink-selftest.c.o += -Os
target-flags-kernel-tests-fs-f2fs-resize-selftest.c.o += -Os
target-kernel-tests-fs += $(if $(CONFIG_F2FS_FS),$(O)/kernel/tests/fs/f2fs-shrink-guard-selftest.c.o)
target-flags-kernel-tests-fs-f2fs-namespace-selftest.c.o += -Os
target-kernel-tests-fs += $(O)/kernel/tests/fs/file-metadata-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/fscrypt-context-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/fscrypt-software-selftest.c.o
target-kernel-tests-fs += $(if $(CONFIG_EXT4_FS),$(O)/kernel/tests/fs/ext4-fscrypt-selftest.c.o)
target-kernel-tests-fs += $(if $(CONFIG_EXT4_FS),$(O)/kernel/tests/fs/ext4-write-selftest.c.o)
target-kernel-tests-fs += $(if $(CONFIG_EXT4_FS),$(O)/kernel/tests/fs/ext4-disk-selftest.c.o)
target-kernel-tests-fs += $(O)/kernel/tests/fs/fat-read-cache-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/fat-readonly-firmware-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/fat-firmware-parity-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/sysfs-attributes-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/block-stat-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/file-read-guard-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/file-lock-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/procfs-shared-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/dirent-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/tmpfs-lifetime-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/tmpfs-offset-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/tmpfs-link-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/deleted-dir-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/initramfs-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fixtures/initramfs-vectors.S.o
$(O)/kernel/tests/fixtures/initramfs-vectors.S.o: \
	$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/one.cpio \
	$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/two.cpio \
	$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/two.cpio.gz \
	$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/two.cpio.xz \
	$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/two.cpio.lzma \
	$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/one.cpio.bz2 \
	$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/one.cpio.legacy.lz4 \
	$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/two.cpio.lz4 \
	$(TOPDIR)/kernel/tests/fixtures/initramfs-vectors/one.cpio.zst
target-kernel-tests-fs += $(O)/kernel/tests/fs/kifs-cpio-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/p9-transport-selftest.c.o
target-kernel-tests-fs += $(O)/kernel/tests/fs/pipe-stream-selftest.c.o
target-kernel-tests-fs += $(if $(CONFIG_9P_FS),$(O)/kernel/tests/fs/9p-fid-selftest.c.o)
target-kernel-tests-fs += $(if $(CONFIG_FUSE_FS),$(O)/kernel/tests/fs/fuse-selftest.c.o)
