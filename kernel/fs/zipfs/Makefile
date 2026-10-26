target-kernel-fs-zipfs += $(O)/kernel/fs/zipfs/zipfs.c.o
target-kernel-fs-zipfs += $(O)/kernel/fs/zipfs/zipfs-file.c.o
target-flags-kernel-fs-zipfs += -I$(TOPDIR)/libs/libzip -I$(TOPDIR)/libs/libzip/include \
	-I$(TOPDIR)/libs/libzip/upstream/lib
$(O)/kernel/fs/zipfs/builtin.a: $(target-kernel-fs-zipfs)
target-kernel-fs += $(O)/kernel/fs/zipfs/builtin.a
