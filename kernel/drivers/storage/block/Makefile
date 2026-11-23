target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/core.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/buffer.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/stats-bus.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/crypto.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/readonly.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/crypto-readonly.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/block-disk.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/block-links.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/block-registry.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/block-objects.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/block-raw-io.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/block-partition.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/gpt.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/msdos.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/eltorito.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/loop.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/loop-objects.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/ramdisk.c.o
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/virtio-block.c.o
target-kernel-drivers-storage-block += $(if $(CONFIG_ZRAM),$(O)/kernel/drivers/storage/block/zram.c.o)
ifeq ($(CONFIG_FULL_SELFTEST),y)
target-kernel-drivers-storage-block += $(O)/kernel/drivers/storage/block/virtio-block-hwkm.c.o
endif
$(O)/kernel/drivers/storage/block/builtin.a: $(target-kernel-drivers-storage-block)
target-kernel-drivers-storage += $(O)/kernel/drivers/storage/block/builtin.a
