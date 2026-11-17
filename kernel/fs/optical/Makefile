target-kernel-fs-optical += $(O)/kernel/fs/optical/block.c.o
target-kernel-fs-optical += $(O)/kernel/fs/optical/cache.c.o
target-kernel-fs-optical += $(O)/kernel/fs/optical/node.c.o
target-kernel-fs-optical += $(O)/kernel/fs/optical/filemap.c.o
target-kernel-fs-optical += $(O)/kernel/fs/optical/vfs.c.o
target-kernel-fs-optical += $(if $(filter y,$(CONFIG_EROFS_FS) $(CONFIG_F2FS_FS)),$(O)/kernel/fs/optical/lz4.c.o)
$(O)/kernel/fs/optical/builtin.a: $(target-kernel-fs-optical)
target-kernel-fs += $(O)/kernel/fs/optical/builtin.a
