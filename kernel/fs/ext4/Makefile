include $(TOPDIR)/kernel/fs/ext4/super/Makefile
include $(TOPDIR)/kernel/fs/ext4/map/Makefile
include $(TOPDIR)/kernel/fs/ext4/dir/Makefile
target-kernel-fs-ext4 += $(target-kernel-fs-ext4-super)
target-kernel-fs-ext4 += $(target-kernel-fs-ext4-map)
target-kernel-fs-ext4 += $(target-kernel-fs-ext4-dir)
target-kernel-fs-ext4 += $(O)/kernel/fs/ext4/metadata.c.o
target-kernel-fs-ext4 += $(O)/kernel/fs/ext4/cache.c.o
target-kernel-fs-ext4 += $(O)/kernel/fs/ext4/crypto.c.o
target-kernel-fs-ext4 += $(O)/kernel/fs/ext4/crypt-control.c.o
target-kernel-fs-ext4 += $(O)/kernel/fs/ext4/checksum.c.o
target-kernel-fs-ext4 += $(O)/kernel/fs/ext4/journal.c.o
target-kernel-fs-ext4 += $(O)/kernel/fs/ext4/quota.c.o
target-kernel-fs-ext4 += $(O)/kernel/fs/ext4/probe.c.o
$(O)/kernel/fs/ext4/builtin.a: $(target-kernel-fs-ext4)
target-kernel-fs += $(O)/kernel/fs/ext4/builtin.a
