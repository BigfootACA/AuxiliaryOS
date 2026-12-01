target-kernel-fs-cpio += $(O)/kernel/fs/cpio/core.c.o
target-kernel-fs-cpio += $(O)/kernel/fs/cpio/parser.c.o
target-kernel-fs-cpio += $(O)/kernel/fs/cpio/ascii.c.o
target-kernel-fs-cpio += $(O)/kernel/fs/cpio/newc.c.o
target-kernel-fs-cpio += $(O)/kernel/fs/cpio/crc.c.o
target-kernel-fs-cpio += $(O)/kernel/fs/cpio/initramfs.c.o
target-kernel-fs-cpio += $(O)/kernel/fs/cpio/bootconfig.c.o
ifeq ($(CONFIG_INITRAMFS_BUILTIN),y)
$(O)/kernel/fs/cpio/builtin.S.o: $(O)/initramfs.cpio
$(O)/kernel/fs/cpio/builtin.S.o: target-flags-kernel-fs-cpio += -DOUTDIR=$(O)
target-kernel-fs-cpio += $(O)/kernel/fs/cpio/builtin.S.o
endif
$(O)/kernel/fs/cpio/builtin.a: $(target-kernel-fs-cpio)
target-kernel-fs += $(O)/kernel/fs/cpio/builtin.a
