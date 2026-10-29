obj-y := sram.c.o
obj-$(CONFIG_QCOM_COINCELL) += qcom-coincell-misc.c.o
obj-$(CONFIG_QCOM_EUD) += qcom-eud.c.o
obj-$(CONFIG_QCOM_FASTRPC) += qcom-fastrpc.c.o
obj-$(CONFIG_VIRTIO_BALLOON) += virtio-balloon.c.o
obj-$(CONFIG_VIRTIO_MEM) += virtio-mem.c.o
obj-$(CONFIG_PVPANIC) += pvpanic.c.o
obj-y += tpm-tis-core.c.o
obj-$(CONFIG_TCG_TIS_MMIO) += tpm-tis-mmio.c.o
obj-$(CONFIG_TCG_TIS_I2C) += tpm-tis-i2c.c.o
target-kernel-drivers-misc += $(addprefix $(O)/kernel/drivers/misc/,$(obj-y))
$(O)/kernel/drivers/misc/builtin.a: $(target-kernel-drivers-misc)
target-kernel-drivers += $(O)/kernel/drivers/misc/builtin.a
