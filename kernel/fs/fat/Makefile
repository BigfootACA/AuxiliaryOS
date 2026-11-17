include $(TOPDIR)/kernel/fs/fat/super/Makefile
include $(TOPDIR)/kernel/fs/fat/dir/Makefile
target-kernel-fs-fat += $(target-kernel-fs-fat-super)
target-kernel-fs-fat += $(target-kernel-fs-fat-dir)
target-kernel-fs-fat += $(O)/kernel/fs/fat/file.c.o
target-kernel-fs-fat += $(O)/kernel/fs/fat/cache.c.o
target-kernel-fs-fat += $(O)/kernel/fs/fat/super/recovery.c.o
target-kernel-fs-fat += $(O)/kernel/fs/fat/read-cache.c.o
target-kernel-fs-fat += $(O)/kernel/fs/fat/metadata.c.o
target-kernel-fs-fat += $(O)/kernel/fs/fat/label.c.o
target-kernel-fs-fat += $(O)/kernel/fs/fat/driver.c.o
target-kernel-fs-fat += $(O)/kernel/fs/fat/probe.c.o
$(O)/kernel/fs/fat/builtin.a: $(target-kernel-fs-fat)
target-kernel-fs += $(O)/kernel/fs/fat/builtin.a
